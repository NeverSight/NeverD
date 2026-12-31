//===- FastX86WindowsTests.cpp - Fast decompile route on 32-bit Windows ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on a small hand-assembled 32-bit Windows image:
/// what differs there from the 32-bit x86 code of FastX86Tests.cpp. A
/// Windows routine may take its arguments off the stack as it returns. A
/// call of an import is read with what the image and NeverD's declarations
/// say it takes off, and a call nothing says that of with what the caller's
/// own returns, joins, loops and jumps need it to have taken off.
///
/// Each source of what an import takes off is checked twice: in a function
/// that restores its stack pointer from a frame register, which can be
/// read only where the source says, and in one that returns by counting,
/// whose return finds the stack pointer where it started only where the
/// amount is right.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastWalk.h"
#include "../../lib/fast/X86/FastWin64Arguments.h"
#include "../../lib/fast/X86/FastX86ImportPops.h"
#include "FastTestImage.h"

#include "neverd/fast/FastDecompile.h"
#include "neverd/fast/Limits.h"
#include "neverd/loader/ExceptionFunction.h"
#include "neverd/loader/LanguageEHRegistration.h"
#include "neverd/types/HeaderLibrary.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

// The image's code, at 0x401000, each function on a boundary of 16 bytes:
//
//   calls_sleep:         push $100; call *Sleep; xor %eax, %eax; ret
//   frame_sleep:         push %ebp; mov %esp, %ebp; push $100; call *Sleep;
//                        leave; ret
//   calls_mystery:       push $2; push $1; call *nd_mystery; ret
//   calls_mystery_cdecl: push $1; call *nd_mystery_cdecl; add $4, %esp; ret
//   mystery_in_frame:    push %ebp; mov %esp, %ebp; push $1;
//                        call *nd_mystery; leave; ret
//   mystery_paths:       mov 4(%esp), %eax; test %eax, %eax; je 1f;
//                        push $1; call *nd_mystery; jmp 2f;
//                        1: push $3; push $2; call *nd_mystery_cdecl; 2: ret
//   mystery_too_much:    push $1; call *nd_mystery; add $8, %esp; ret
//   frame_loop:          push %ebp; mov %esp, %ebp; push %ebx;
//                        mov 8(%ebp), %ebx; 1: push %ebx;
//                        call *nd_mystery_cdecl; add $4, %esp; dec %ebx;
//                        jne 1b; mov -4(%ebp), %ebx; leave; ret
//   mystery_then_jump:   push $1; call *nd_mystery; jmp calls_sleep
//   thunk_sleep:         jmp *Sleep
//   calls_thunk_sleep:   push $7; call thunk_sleep; ret
//   thunk_mystery:       jmp *nd_mystery
//   calls_thunk_mystery: push $7; call thunk_mystery; ret
//   stub_sleep:          jmp *Sleep             (the loader's stub of Sleep)
//   calls_stub_sleep:    push $8; call stub_sleep; ret
//   stub_mystery:        jmp *nd_mystery        (likewise of nd_mystery)
//   calls_stub_mystery:  push $9; call stub_mystery; ret
//   calls_decorated:     push $2; push $1; call *nd_decorated; ret
//   frame_decorated:     push %ebp; mov %esp, %ebp; push $2; push $1;
//                        call *nd_decorated; leave; ret
//   calls_declared:      push $2; push $1; call *GetProcAddress; ret
//   frame_declared:      push %ebp; mov %esp, %ebp; push $2; push $1;
//                        call *GetProcAddress; leave; ret
//   calls_puts:          push $1; call *puts; add $4, %esp; ret
//   frame_puts:          push %ebp; mov %esp, %ebp; push $1; call *puts;
//                        leave; ret
//   calls_pointer:       mov 4(%esp), %eax; push $5; call *%eax; ret
//   frame_plain:         push %ebp; mov %esp, %ebp; push $4; call *nd_plain;
//                        leave; ret
//   moves_stack:         pop %ecx; sub $8, %esp; push %ecx; ret
//   frame_moves_stack:   push %ebp; mov %esp, %ebp; call moves_stack;
//                        movl $1, (%esp); leave; ret
//   frame_bare:          push %ebp; mov %esp, %ebp; push $4; call *nd_bare;
//                        leave; ret
//   frame_close:         push %ebp; mov %esp, %ebp; push $4;
//                        call *CloseHandle; leave; ret
//   calls_close:         push $4; call *CloseHandle; ret
//   runs_into:           push %ebp; mov %esp, %ebp; push $1; call *nd_mystery;
//                        nop and padding, into
//   run_into:            leave; ret
constexpr uint8_t Code[] = {
    0x6a, 0x64, 0xff, 0x15, 0x00, 0x30, 0x40, 0x00, 0x31, 0xc0, 0xc3, 0x2e,
    0x8d, 0x74, 0x26, 0x00, 0x55, 0x89, 0xe5, 0x6a, 0x64, 0xff, 0x15, 0x00,
    0x30, 0x40, 0x00, 0xc9, 0xc3, 0x8d, 0x76, 0x00, 0x6a, 0x02, 0x6a, 0x01,
    0xff, 0x15, 0x04, 0x30, 0x40, 0x00, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00,
    0x6a, 0x01, 0xff, 0x15, 0x08, 0x30, 0x40, 0x00, 0x83, 0xc4, 0x04, 0xc3,
    0x8d, 0x74, 0x26, 0x00, 0x55, 0x89, 0xe5, 0x6a, 0x01, 0xff, 0x15, 0x04,
    0x30, 0x40, 0x00, 0xc9, 0xc3, 0x8d, 0x76, 0x00, 0x8b, 0x44, 0x24, 0x04,
    0x85, 0xc0, 0x74, 0x0a, 0x6a, 0x01, 0xff, 0x15, 0x04, 0x30, 0x40, 0x00,
    0xeb, 0x0a, 0x6a, 0x03, 0x6a, 0x02, 0xff, 0x15, 0x08, 0x30, 0x40, 0x00,
    0xc3, 0x8d, 0x76, 0x00, 0x6a, 0x01, 0xff, 0x15, 0x04, 0x30, 0x40, 0x00,
    0x83, 0xc4, 0x08, 0xc3, 0x8d, 0x74, 0x26, 0x00, 0x55, 0x89, 0xe5, 0x53,
    0x8b, 0x5d, 0x08, 0x53, 0xff, 0x15, 0x08, 0x30, 0x40, 0x00, 0x83, 0xc4,
    0x04, 0x4b, 0x75, 0xf3, 0x8b, 0x5d, 0xfc, 0xc9, 0xc3, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x6a, 0x01, 0xff, 0x15, 0x04, 0x30, 0x40, 0x00,
    0xe9, 0x53, 0xff, 0xff, 0xff, 0x8d, 0x76, 0x00, 0xff, 0x25, 0x00, 0x30,
    0x40, 0x00, 0x66, 0x90, 0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0x6a, 0x07, 0xe8, 0xe9, 0xff, 0xff, 0xff, 0xc3, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0xff, 0x25, 0x04, 0x30, 0x40, 0x00, 0x66, 0x90,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x6a, 0x07, 0xe8, 0xe9,
    0xff, 0xff, 0xff, 0xc3, 0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0xff, 0x25, 0x00, 0x30, 0x40, 0x00, 0x66, 0x90, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x6a, 0x08, 0xe8, 0xe9, 0xff, 0xff, 0xff, 0xc3,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0xff, 0x25, 0x04, 0x30,
    0x40, 0x00, 0x66, 0x90, 0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0x6a, 0x09, 0xe8, 0xe9, 0xff, 0xff, 0xff, 0xc3, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x6a, 0x02, 0x6a, 0x01, 0xff, 0x15, 0x0c, 0x30,
    0x40, 0x00, 0xc3, 0x2e, 0x8d, 0x74, 0x26, 0x00, 0x55, 0x89, 0xe5, 0x6a,
    0x02, 0x6a, 0x01, 0xff, 0x15, 0x0c, 0x30, 0x40, 0x00, 0xc9, 0xc3, 0x90,
    0x6a, 0x02, 0x6a, 0x01, 0xff, 0x15, 0x10, 0x30, 0x40, 0x00, 0xc3, 0x2e,
    0x8d, 0x74, 0x26, 0x00, 0x55, 0x89, 0xe5, 0x6a, 0x02, 0x6a, 0x01, 0xff,
    0x15, 0x10, 0x30, 0x40, 0x00, 0xc9, 0xc3, 0x90, 0x6a, 0x01, 0xff, 0x15,
    0x14, 0x30, 0x40, 0x00, 0x83, 0xc4, 0x04, 0xc3, 0x8d, 0x74, 0x26, 0x00,
    0x55, 0x89, 0xe5, 0x6a, 0x01, 0xff, 0x15, 0x14, 0x30, 0x40, 0x00, 0xc9,
    0xc3, 0x8d, 0x76, 0x00, 0x8b, 0x44, 0x24, 0x04, 0x6a, 0x05, 0xff, 0xd0,
    0xc3, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00, 0x55, 0x89, 0xe5, 0x6a,
    0x04, 0xff, 0x15, 0x18, 0x30, 0x40, 0x00, 0xc9, 0xc3, 0x8d, 0x76, 0x00,
    0x59, 0x83, 0xec, 0x08, 0x51, 0xc3, 0x66, 0x90, 0x2e, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x55, 0x89, 0xe5, 0xe8, 0xe8, 0xff, 0xff, 0xff,
    0xc7, 0x04, 0x24, 0x01, 0x00, 0x00, 0x00, 0xc9, 0xc3, 0x8d, 0xb4, 0x26,
    0x00, 0x00, 0x00, 0x00, 0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x89, 0xe5, 0x6a, 0x04, 0xff, 0x15, 0x1c, 0x30, 0x40, 0x00, 0xc9,
    0xc3, 0x8d, 0x76, 0x00, 0x55, 0x89, 0xe5, 0x6a, 0x04, 0xff, 0x15, 0x20,
    0x30, 0x40, 0x00, 0xc9, 0xc3, 0x8d, 0x76, 0x00, 0x6a, 0x04, 0xff, 0x15,
    0x20, 0x30, 0x40, 0x00, 0xc3, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x89, 0xe5, 0x6a, 0x01, 0xff, 0x15, 0x04, 0x30, 0x40, 0x00, 0x90,
    0x8d, 0x74, 0x26, 0x00, 0xc9, 0xc3, 0x8d, 0xb6, 0x00, 0x00, 0x00, 0x00,
    0x2e, 0x8d, 0xb4, 0x26, 0x00, 0x00, 0x00, 0x00,
};

constexpr va_t Base = 0x400000, Text = 0x401000, Slots = 0x403000;
constexpr va_t Sleep = Slots, Mystery = Slots + 4, MysteryCdecl = Slots + 8,
               Decorated = Slots + 12, Declared = Slots + 16, Puts = Slots + 20,
               Plain = Slots + 24, Bare = Slots + 28, Close = Slots + 32;
constexpr va_t StubSleep = 0x4010f0, StubMystery = 0x401110;
constexpr uint8_t SlotBytes[36] = {};

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = Text;
  // A console program: the Windows headers describe its imports.
  Image.DynInfo.PESubsystem = 3;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".idata", Slots,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(SlotBytes), std::end(SlotBytes));
  fasttest::bindImport(Image, "Sleep", Sleep);
  Image.recordImportStub(StubSleep, 0);
  fasttest::bindImport(Image, "nd_mystery", Mystery);
  Image.recordImportStub(StubMystery, 1);
  fasttest::bindImport(Image, "nd_mystery_cdecl", MysteryCdecl);
  fasttest::bindImport(Image, "nd_decorated", Decorated);
  fasttest::bindImport(Image, "GetProcAddress", Declared);
  fasttest::bindImport(Image, "puts", Puts);
  fasttest::bindImport(Image, "nd_plain", Plain);
  fasttest::bindImport(Image, "nd_bare", Bare);
  Image.Imports.back().Module = "other.dll";
  fasttest::bindImport(Image, "CloseHandle", Close);
  // The import library's name for the slot spells what its routine takes.
  Symbol Spelled;
  Spelled.Name = "__imp__nd_decorated@8";
  Spelled.Addr = Decorated;
  Image.Symbols.push_back(Spelled);
  // And that of a routine called as a C routine spells nothing, beside
  // the names of a library that spells no bytes in any, and that of a
  // routine the headers declare to take its argument off.
  for (const auto &[Name, Slot] :
       {std::pair<const char *, va_t>{"__imp__nd_plain", Plain},
        {"__imp__nd_bare", Bare},
        {"__imp__CloseHandle", Close}}) {
    Symbol Plainly;
    Plainly.Name = Name;
    Plainly.Addr = Slot;
    Image.Symbols.push_back(Plainly);
  }
  return Image;
}

std::string decompile() {
  return fasttest::decompile(
      fixtureImage(),
      {{0x401000, "calls_sleep"},         {0x401010, "frame_sleep"},
       {0x401020, "calls_mystery"},       {0x401030, "calls_mystery_cdecl"},
       {0x401040, "mystery_in_frame"},    {0x401050, "mystery_paths"},
       {0x401070, "mystery_too_much"},    {0x401080, "frame_loop"},
       {0x4010a0, "mystery_then_jump"},   {0x4010b0, "thunk_sleep"},
       {0x4010c0, "calls_thunk_sleep"},   {0x4010d0, "thunk_mystery"},
       {0x4010e0, "calls_thunk_mystery"}, {0x401100, "calls_stub_sleep"},
       {0x401120, "calls_stub_mystery"},  {0x401130, "calls_decorated"},
       {0x401140, "frame_decorated"},     {0x401150, "calls_declared"},
       {0x401160, "frame_declared"},      {0x401170, "calls_puts"},
       {0x401180, "frame_puts"},          {0x401190, "calls_pointer"},
       {0x4011a0, "frame_plain"},         {0x4011b0, "moves_stack"},
       {0x4011c0, "frame_moves_stack"},   {0x4011e0, "frame_bare"},
       {0x4011f0, "frame_close"},         {0x401200, "calls_close"},
       {0x401210, "runs_into"},           {0x401220, "run_into"}});
}

/// Whether \p Name was left out of \p Text.
bool leftOut(const std::string &Text, const std::string &Name) {
  return Text.find("// " + Name + " at ") != std::string::npos;
}

TEST(FastX86Windows, MatchesEveryConfiguredImportDeclaration) {
  for (types::HeaderLibrary Library :
       {types::HeaderLibrary::WindowsUserX86,
        types::HeaderLibrary::WindowsKernelX86}) {
    std::string Error;
    const auto *Headers = types::headerLibrary(Library, &Error);
    ASSERT_NE(Headers, nullptr) << Error;
    ASSERT_FALSE(Headers->prototypes().empty());
    for (const auto &Entry : Headers->prototypes()) {
      const llvm::StringRef Name = Entry.getKey();
      const auto Hit = fast::x86ImportDeclaration(Library, Name);
      ASSERT_TRUE(Hit.Found) << Name.str();
      EXPECT_EQ(Hit.Bytes, fast::x86DeclaredPops(*Headers, *Entry.second))
          << Name.str();
    }
    constexpr auto WithSuffix =
        llvm::StringLiteral::withInnerNUL("GetProcAddress\0suffix");
    EXPECT_FALSE(fast::x86ImportDeclaration(Library, "").Found);
    EXPECT_FALSE(fast::x86ImportDeclaration(Library, WithSuffix).Found);
    EXPECT_FALSE(
        fast::x86ImportDeclaration(Library, "nd_missing_import").Found);
  }
}

TEST(FastX86Windows, MatchesEveryConfiguredWin64KernelDeclaration) {
  const auto *Kernel =
      types::headerLibrary(types::HeaderLibrary::WindowsKernelX64);
  const auto *User = types::headerLibrary(types::HeaderLibrary::WindowsUserX64);
  ASSERT_NE(Kernel, nullptr);
  ASSERT_NE(User, nullptr);
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.DynInfo.PESubsystem = 1;
  for (const auto *Library : {Kernel, User})
    for (const auto &Entry : Library->prototypes()) {
      const auto Name = Entry.getKey();
      EXPECT_EQ(fast::x64WindowsKernelArguments(Image, Name),
                fast::win64KernelDeclaration(*Kernel, *User, Name))
          << Name.str();
    }
  const auto Empty =
      fast::x64WindowsKernelArguments(Image, "KeQueryTimeIncrement");
  ASSERT_TRUE(Empty);
  EXPECT_TRUE(Empty->empty());
  constexpr auto WithSuffix =
      llvm::StringLiteral::withInnerNUL("KeSetPriorityThread\0suffix");
  EXPECT_FALSE(fast::x64WindowsKernelArguments(Image, WithSuffix));
  EXPECT_FALSE(fast::x64WindowsKernelArguments(Image, ""));
  Image.DynInfo.PESubsystem.reset();
  EXPECT_FALSE(fast::x64WindowsKernelArguments(Image, "KeSetPriorityThread"));
}

TEST(FastX86Windows, RequiresAFixedWin64IntegerLayout) {
  types::TypeLibrary Kernel, User;
  types::FunctionDef F;
  F.Return = types::makeBuiltin(types::Builtin::Void);
  F.Params.push_back({"count", types::makeBuiltin(types::Builtin::Int)});
  const auto Declare = [&](types::TypeLibrary &Library, const char *Name) {
    Library.definePrototype(Name, std::make_shared<types::FunctionDef>(F));
  };
  Declare(User, "NtExample");
  EXPECT_FALSE(fast::win64KernelDeclaration(Kernel, User, "NtExample"));
  Declare(User, "ZwExample");
  EXPECT_TRUE(fast::win64KernelDeclaration(Kernel, User, "NtExample"));
  F.Params.front().Type = types::makeBuiltin(types::Builtin::UShort);
  Declare(Kernel, "ZwExample");
  EXPECT_FALSE(fast::win64KernelDeclaration(Kernel, User, "NtExample"));
  EXPECT_FALSE(fast::win64KernelDeclaration(Kernel, User, "ZwExample"));

  F.Variadic = true;
  EXPECT_FALSE(fast::win64IntegerArguments(Kernel, F));
  F.Variadic = false;
  F.Convention = types::CallingConvention::Vectorcall;
  EXPECT_FALSE(fast::win64IntegerArguments(Kernel, F));
  F.Convention = types::CallingConvention::Win64;
  F.Params.front().Type = types::makeNamed("Unknown", types::TypeKind::Typedef);
  EXPECT_FALSE(fast::win64IntegerArguments(Kernel, F));
  F.Params.front().Type = types::makeBuiltin(types::Builtin::Float);
  EXPECT_FALSE(fast::win64IntegerArguments(Kernel, F));

  auto Record = std::make_shared<types::RecordDef>();
  Record->Size = 16;
  F.Params.front().Type = types::makeRecord(Record);
  const auto Indirect = fast::win64IntegerArguments(Kernel, F);
  ASSERT_TRUE(Indirect);
  EXPECT_EQ(*Indirect, fast::Win64Arguments{8});
  F.Return = F.Params.front().Type;
  EXPECT_FALSE(fast::win64IntegerArguments(Kernel, F));
}

// A Windows API routine takes its arguments off the stack as it returns:
// the catalog says Sleep takes its one word off.
TEST(FastX86Windows, ReadsWhatACatalogRoutineTakesOff) {
  const std::string Text = decompile();
  EXPECT_NE(
      functionText(Text, "calls_sleep").find("    Sleep(0x64);\n    return 0;"),
      std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "frame_sleep").find("return Sleep(0x64);"),
            std::string::npos)
      << Text;
}

// Where no header library describes the image, as for a subsystem none
// describes, the catalog still says what Sleep takes off, and nothing
// says what GetProcAddress does.
TEST(FastX86Windows, ReadsTheCatalogWhereNoHeadersDescribeTheImage) {
  BinaryImage Image = fixtureImage();
  Image.DynInfo.PESubsystem.reset();
  const std::string Text = fasttest::decompile(
      Image, {{0x401010, "frame_sleep"}, {0x401160, "frame_declared"}});
  EXPECT_NE(functionText(Text, "frame_sleep").find("return Sleep(0x64);"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "frame_declared").find("stack cleanup unknown"),
            std::string::npos)
      << Text;
}

// The name an import library gives an import's slot spells the bytes its
// routine takes off: `__imp__nd_decorated@8`.
TEST(FastX86Windows, ReadsWhatAnImportTakesOffFromItsSlotName) {
  const std::string Text = decompile();
  for (const char *Name : {"calls_decorated", "frame_decorated"})
    EXPECT_NE(functionText(Text, Name).find("return nd_decorated(1, 2);"),
              std::string::npos)
        << Name << "\n"
        << Text;
}

// The name an import library gives the slot of a routine its callers
// were compiled to call as a C routine spells no bytes: `__imp__nd_plain`.
TEST(FastX86Windows, ReadsAnImportWhoseSlotNameSpellsNoBytesAsLeavingThem) {
  const std::string Function = functionText(decompile(), "frame_plain");
  EXPECT_NE(Function.find("return nd_plain(4);"), std::string::npos)
      << Function;
}

// A slot name that spells no bytes says nothing where its library's names
// spell none: a linker may bind a stdcall call to such a name. Nor does it
// where the headers declare the routine to take its argument off; there
// the caller's return finds what it took.
TEST(FastX86Windows, TrustsASlotNameWithoutBytesOnlyWhereNothingContradicts) {
  const std::string Text = decompile();
  for (const char *Name : {"frame_bare", "frame_close"})
    EXPECT_NE(functionText(Text, Name).find("stack cleanup unknown"),
              std::string::npos)
        << Text;
  EXPECT_NE(functionText(Text, "calls_close").find("return CloseHandle(4);"),
            std::string::npos)
      << Text;
}

// The Windows headers declare GetProcAddress stdcall, with two words.
TEST(FastX86Windows, ReadsWhatAnImportTakesOffFromTheWindowsHeaders) {
  const std::string Text = decompile();
  EXPECT_EQ(functionText(Text, "frame_declared").find("stack cleanup unknown"),
            std::string::npos);
  for (const char *Name : {"calls_declared", "frame_declared"})
    EXPECT_NE(functionText(Text, Name).find("return GetProcAddress(1, 2);"),
              std::string::npos)
        << Name << "\n"
        << Text;
}

// A routine of the C runtime leaves its arguments for its caller to take.
TEST(FastX86Windows, ReadsACRuntimeRoutineAsLeavingItsArguments) {
  const std::string Text = decompile();
  for (const char *Name : {"calls_puts", "frame_puts"})
    EXPECT_NE(functionText(Text, Name).find("return puts(1);"),
              std::string::npos)
        << Name << "\n"
        << Text;
}

// What a call nothing is known of took off is found from where the
// function's return needs the stack pointer: all it was passed, nothing,
// or the word a call through a pointer was passed.
TEST(FastX86Windows, FindsWhatAnUnknownCallTookOffFromTheReturn) {
  const std::string Text = decompile();
  EXPECT_NE(
      functionText(Text, "calls_mystery").find("return nd_mystery(1, 2);"),
      std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "calls_mystery_cdecl")
                .find("return nd_mystery_cdecl(1);"),
            std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "calls_pointer").find("return (*stack_4)(5);"),
            std::string::npos)
      << Text;
}

// A call the text writes a note of keeps its own line, though only its
// block's test reads its result: the note says what is not known of it.
//
//   tested: push %ebp; mov %esp, %ebp; push $1; call *nd_mystery;
//           test %eax, %eax; je 1f; mov $5, %eax; leave; ret;
//           1: mov $7, %eax; leave; ret
TEST(FastX86Windows, ACallWithANoteKeepsItsLineBesideTheTestThatReadsIt) {
  static constexpr uint8_t Bytes[] = {
      0x55, 0x89, 0xe5, 0x6a, 0x01, 0xff, 0x15, 0x00, 0x20, 0x40,
      0x00, 0x85, 0xc0, 0x74, 0x07, 0xb8, 0x05, 0x00, 0x00, 0x00,
      0xc9, 0xc3, 0xb8, 0x07, 0x00, 0x00, 0x00, 0xc9, 0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  Image.DynInfo.PESubsystem = 3;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  static constexpr uint8_t Slot[4] = {};
  fasttest::mapBytes(Image, ".idata", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "nd_mystery", 0x402000);
  const std::string Text = functionText(
      fasttest::decompile(Image, {{0x401000, "tested"}}), "tested");
  EXPECT_NE(Text.find("    uint32_t v1 = nd_mystery(1); // stack cleanup "
                      "unknown, stack pointer replaced before use\n"
                      "    if (v1 == 0) {\n"),
            std::string::npos)
      << Text;
}

// Where two paths meet, the stack pointer is one place whatever their
// calls took off; the return says the rest.
TEST(FastX86Windows, FindsWhatUnknownCallsTookOffWherePathsMeet) {
  const std::string Function = functionText(decompile(), "mystery_paths");
  EXPECT_NE(Function.find("v1 = nd_mystery(1);"), std::string::npos)
      << Function;
  EXPECT_NE(Function.find("v2 = nd_mystery_cdecl(2, 3);"), std::string::npos)
      << Function;
}

// A loop brings the stack pointer back to where it starts, which says what
// a call in it took off where the function restores its stack pointer
// from a frame register before it returns.
TEST(FastX86Windows, FindsWhatAnUnknownCallTookOffFromItsLoop) {
  const std::string Function = functionText(decompile(), "frame_loop");
  EXPECT_NE(Function.find("v1 = nd_mystery_cdecl(ebx);"), std::string::npos)
      << Function;
}

// Restoring ESP from EBP discards the unknown amount. Keep the call
// and its arguments. A contradictory amount at a return still fails.
TEST(FastX86Windows, DistinguishesUnusedCleanupFromContradictoryCleanup) {
  const std::string Text = decompile();
  const std::string Frame = functionText(Text, "mystery_in_frame");
  EXPECT_NE(Frame.find("nd_mystery(1); // stack cleanup unknown"),
            std::string::npos)
      << Frame;
  EXPECT_NE(Frame.find("return "), std::string::npos) << Frame;
  EXPECT_NE(Text.find("// mystery_too_much at 0x401070 is left out: what "
                      "the calls at 0x401072 take off the stack does not "
                      "bring the stack pointer to one place where its paths "
                      "meet or it returns"),
            std::string::npos)
      << Text;
  EXPECT_FALSE(leftOut(Text, "frame_loop")) << Text;
}

BinaryImage stackFixture(const std::vector<uint8_t> &Bytes) {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  return Image;
}

TEST(FastX86Windows, SeparatesSeveralStartsInsideOneImmediate) {
  // JZ enters the literal as XOR EAX,EAX / INC EAX / INC EAX.
  // The MOV path and the short instructions converge at RET.
  const auto Image =
      stackFixture({0x85, 0xc9, 0x74, 1, 0xb8, 0x31, 0xc0, 0x40, 0x40, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_35"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &F = View.Functions.front();
  EXPECT_TRUE(F.LeftOut.empty()) << F.LeftOut;
  EXPECT_NE(F.Text.find("Overlapping instruction streams"), std::string::npos)
      << F.Text;
  EXPECT_NE(F.Text.find("if ("), std::string::npos) << F.Text;
  std::vector<va_t> Locations;
  for (auto [At, Row] : F.Instructions)
    Locations.push_back(At - Text);
  EXPECT_EQ(Locations, (std::vector<va_t>{0, 2, 4, 5, 7, 8, 9}));
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("overlap"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsTheOtherStreamWhenAnInteriorStartDoesNotDecode) {
  // The taken branch targets a truncated CALL inside the MOV immediate.
  const auto Image =
      stackFixture({0x85, 0xc9, 0x74, 4, 0xb8, 7, 0, 0, 0xe8, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_90"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find("no instruction decodes at 0x401008"),
            std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("return "), std::string::npos) << Page.Text;
  std::vector<va_t> Starts;
  for (auto [At, Row] : Page.Instructions)
    Starts.push_back(At - Text);
  EXPECT_EQ(Starts, (std::vector<va_t>{0, 2, 4, 9}));
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsALocalInstructionAroundAnInteriorStackStop) {
  // JZ enters a MOV literal at CALL ECX / ADD ESP,2 / RET. The MOV
  // itself falls through to ADD AL,BL / RET with an intact stack. The
  // writable RET cannot be quoted to stand in for the disputed return.
  auto Image = stackFixture(
      {0x85, 0xc0, 0x74, 1, 0xb8, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3, 0xc3});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_348"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("return "), std::string::npos) << Page.Text;
  EXPECT_EQ(Page.Text.find("(*ecx)"), std::string::npos);
  std::vector<va_t> Starts;
  for (const auto &Position : Page.Instructions)
    Starts.push_back(Position.first - Text);
  EXPECT_EQ(Starts, (std::vector<va_t>{0, 2, 4, 9, 11}));
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("overlap"), std::string::npos);
}

TEST(FastX86Windows, KeepsTheOpaqueFloatingStreamBeforeAnInteriorCut) {
  // The taken arm runs FXCH ST(1) and a short jump inside the MOV
  // literal. The integer stream survives even with an opaque x87 bank.
  const auto Image =
      stackFixture({0x85, 0xc0, 0x74, 1, 0xb8, 0xd9, 0xc9, 0xeb, 0, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Text, "nd_fixture_349"}}, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Floating stack not modeled"), std::string::npos)
      << Page.Text;
  std::vector<va_t> Starts;
  for (const auto &Position : Page.Instructions)
    Starts.push_back(Position.first - Text);
  EXPECT_EQ(Starts, (std::vector<va_t>{0, 2, 4, 5, 7, 9}));
}

TEST(FastX86Windows, KeepsAnUndecodableInteriorTargetInItsOwningRange) {
  // The local arm returns 7. The other jumps across a function entry,
  // into a branch to a truncated CALL inside another MOV immediate.
  const auto Image =
      stackFixture({0x85, 0xc9, 0x74, 7, 0xb8, 7, 0, 0, 0,    0xc3, 0xc3,
                    0x85, 0xc9, 0x74, 4, 0xb8, 3, 0, 0, 0xe8, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_103"}, {Text + 10, "nd_fixture_104"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("return 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("shared continuation at 0x40100B"),
            std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("overlap"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 9);
}

TEST(FastX86Windows, KeepsAnUnplacedLocalExchangeAfterASharedOverlap) {
  // The taken arm enters a different range where another branch lands
  // inside MOV at an incomplete CALL. The local FXCH has no proven ST(1).
  // Neither problem affects the local integer result.
  const auto Image = stackFixture(
      {0x85, 0xc9, 0x74, 9,    0xd9, 0xc9, 0xb8, 7, 0, 0,    0,   0xc3,
       0xc3, 0x85, 0xd2, 0x74, 4,    0xb8, 5,    0, 0, 0xe8, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_361"}, {Text + 12, "nd_fixture_362"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Floating stack not modeled"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("overlap"), std::string::npos);
  EXPECT_NE(Page.Text.find("shared continuation at 0x40100D"),
            std::string::npos);
  EXPECT_NE(Page.Text.find("return 7;"), std::string::npos) << Page.Text;
  EXPECT_EQ(Page.Text.find("return 5;"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 5u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 11);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos);
}

TEST(FastX86Windows, KeepsOnlyTheDecodedUnsupportedEntryInstruction) {
  // VMCALL has no known call contract. The following MOV is unreachable
  // to the listing. At the second entry even the length is unknown.
  const auto Image =
      stackFixture({0x0f, 0x01, 0xc1, 0xb8, 7, 0, 0, 0, 0xc3, 0xe8});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_91"}, {Text + 9, "nd_fixture_92"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_TRUE(Page.Partial);
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xF, 0x1, 0xC1\")"),
            std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("unlifted instruction"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions.back().Partial);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("unlifted instruction"), std::string::npos) << Walk;
}

TEST(FastX86Windows, StopsBeforeUnknownImplicitOutputs) {
  // Store 7, XSTORE, return 9. The store is independent of the unknown
  // register and memory effects. The return is downstream of them.
  const auto Image = stackFixture(
      {0xc7, 0x01, 7, 0, 0, 0, 0x0f, 0xa7, 0xc0, 0xb8, 9, 0, 0, 0, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_319"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find(" = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("unlifted instruction"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return 9"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 6);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos) << Walk;
  EXPECT_NE(Walk.find("unlifted instruction"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsAnUnresolvedJumpThroughAReadOnlySlot) {
  // No fixup or function entry proves the contents of the slot.
  auto Image = stackFixture({0xff, 0x25, 0, 0x20, 0x40, 0});
  const uint8_t Slot[] = {0x40, 0x10, 0x40, 0};
  fasttest::mapBytes(Image, ".rdata", 0x402000, SegmentFlags::Readable, Slot,
                     Slot + sizeof(Slot));
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_320"}};
  const auto Out = fasttest::decompile(Image, Entries);
  EXPECT_FALSE(leftOut(Out, "nd_fixture_320")) << Out;
  EXPECT_NE(Out.find("Partial listing."), std::string::npos) << Out;
  EXPECT_NE(Out.find("goto *g_402000;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("runtime target, not followed"), std::string::npos);
  EXPECT_EQ(Out.find("jumps there"), std::string::npos);
  EXPECT_EQ(Out.find("return "), std::string::npos);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("computed jump"), std::string::npos) << Walk;

  // A reference to the jump's own encoding proves no data slot.
  const auto Code = stackFixture({0xff, 0x25, 0, 0x10, 0x40, 0});
  EXPECT_TRUE(leftOut(fasttest::decompile(Code, Entries), "nd_fixture_320"));
}

TEST(FastX86Windows, KeepsAnOpaqueReadModifyWriteOfAPhysicalRegister) {
  // PXOR MM0,[ECX] / RET. MM0 is both read and overwritten. Its physical
  // identity gives no x87 depth or floating return value.
  auto Image = stackFixture({0x0f, 0xef, 1, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_321"}};
  const auto Out = fasttest::decompile(Image, Entries);
  EXPECT_FALSE(leftOut(Out, "nd_fixture_321")) << Out;
  EXPECT_NE(Out.find("Floating stack not modeled"), std::string::npos);
  EXPECT_NE(Out.find("__asm__(\".byte 0xF, 0xEF, 0x1\")"), std::string::npos)
      << Out;
  EXPECT_EQ(Out.find("long double"), std::string::npos);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("MMX registers"), std::string::npos) << Walk;

  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const auto WritableListing = fasttest::decompile(Image, Entries);
  EXPECT_TRUE(leftOut(WritableListing, "nd_fixture_321")) << WritableListing;
  EXPECT_EQ(WritableListing.find("__asm__"), std::string::npos);
}

TEST(FastX86Windows, ExplainsARelocationSpanningADecodedEntry) {
  // The displacement of a three-byte far JMP overlaps only one byte
  // of a four-byte relocation. Do not publish the file instruction.
  auto Image = stackFixture({0xff, 0x69, 0, 0x10, 0x40, 0, 0xc3});
  Image.DataAddressRelocOperands[Text + 2] = {Text, Text, 4, Text};
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_324"}};
  const auto Out = fasttest::decompile(Image, Entries);
  EXPECT_TRUE(leftOut(Out, "nd_fixture_324")) << Out;
  EXPECT_NE(Out.find("relocation extends past the decoded instruction"),
            std::string::npos)
      << Out;
  EXPECT_EQ(Out.find("__asm__"), std::string::npos);
  EXPECT_EQ(Out.find("File decodes as"), std::string::npos);
}

TEST(FastX86Windows, KeepsAnOpaqueMemoryPushWithoutClaimingAnArgument) {
  // FLD [ECX] / CALL EDX / RET. There is a real memory access but no
  // evidence that the callee consumes the pushed value.
  auto Image = stackFixture({0xd9, 1, 0xff, 0xd2, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_325"}};
  const auto Out = fasttest::decompile(Image, Entries);
  EXPECT_FALSE(leftOut(Out, "nd_fixture_325")) << Out;
  EXPECT_NE(Out.find("Floating stack not modeled"), std::string::npos);
  EXPECT_NE(Out.find("__asm__(\".byte 0xD9, 0x1\")"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("long double"), std::string::npos);
  EXPECT_EQ(Out.find("st0"), std::string::npos);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87 stack holds"), std::string::npos) << Walk;

  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_325"));
}

TEST(FastX86Windows, KeepsAReadOfTheIncomingWordAcrossADisplacedReturn) {
  // One load still names the incoming return slot after PUSH. The other
  // just reloads the saved register. Neither RET is a proved C return.
  const auto Image = stackFixture({0x57, 0x8b, 0x7c, 0x24, 4, 0xc2, 12, 0, 0x57,
                                   0x8b, 0x3c, 0x24, 0xc2, 12, 0});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_326"}, {Text + 8, "nd_fixture_327"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("edi = return_address;"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\"ret 12\")"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 5);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());

  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos);
}

TEST(FastX86Windows, RetainsTheIncomingWordBeforeAnImpossibleCleanup) {
  // The first call sees EDX saved and reloaded from the return slot.
  // The second saves another register. Neither cleanup is possible.
  const auto Image = stackFixture(
      {0x52, 0x8b, 0x54, 0x24, 4, 0xff, 0xd1, 0x83, 0xc4, 6, 0xc3,
       0x50, 0x8b, 0x54, 0x24, 4, 0xff, 0xd1, 0x83, 0xc4, 6, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_328"}, {Text + 11, "nd_fixture_329"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("edx = return_address;"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("(*ecx)"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, RecognizesAnIncomingSavedRegisterFrameAtAMachineReturn) {
  // MOV ESP,ESI / POP ESI restores the register that supplied the frame.
  // Popping a different register leaves the frame origin unverified.
  const auto Image =
      stackFixture({0x89, 0xf4, 0x5e, 0xc3, 0x89, 0xf4, 0x5f, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_330"}, {Text + 4, "nd_fixture_331"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("esi = "), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\"ret\")"), std::string::npos);
  EXPECT_NE(Page.Text.find("Stack pointer at RET"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 3);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, FollowsAnUnmodifiedIncomingFrameAcrossADirectJump) {
  // Both entries jump to MOV ESP,EBP / POP EBP / RET. The first
  // prepares EAX. The second replaces EBP, losing the frame origin.
  for (bool Replace : {false, true}) {
    std::vector<uint8_t> Bytes = Replace
                                     ? std::vector<uint8_t>{0x89, 0xcd}
                                     : std::vector<uint8_t>{0xb8, 7, 0, 0, 0};
    Bytes.insert(Bytes.end(), {0xeb, 1, 0xcc, 0x89, 0xec, 0x5d, 0xc3});
    const auto Image = stackFixture(Bytes);
    const std::vector<std::pair<va_t, std::string>> Entries{
        {Text, "nd_fixture_373"}};
    fast::FastDecompileOutput View;
    ASSERT_FALSE(
        static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
    ASSERT_EQ(View.Functions.size(), 1u);
    const auto &Page = View.Functions.front();
    if (Replace) {
      EXPECT_FALSE(Page.LeftOut.empty()) << Page.Text;
      continue;
    }
    ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
    EXPECT_NE(Page.Text.find("eax = 7;"), std::string::npos) << Page.Text;
    EXPECT_NE(Page.Text.find("__asm__(\"ret\")"), std::string::npos);
    EXPECT_NE(Page.Text.find("Stack pointer at RET"), std::string::npos);
    EXPECT_EQ(Page.Text.find("return 7;"), std::string::npos);
    ASSERT_EQ(Page.Instructions.size(), 5u);
    EXPECT_EQ(Page.Instructions.back().first, Text + Bytes.size() - 1);
    std::string Walk;
    llvm::raw_string_ostream OS(Walk);
    ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
    EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos);
  }
}

TEST(FastX86Windows, KeepsRestoresFromAnIncomingStackArgument) {
  // A stack argument supplies a new frame. Restore three saved
  // registers from it. A single pop cannot establish the same pattern.
  const auto Image = stackFixture({0x8b, 0x64, 0x24, 4, 0x5f, 0x5e, 0x5b, 0xc3,
                                   0x8b, 0x64, 0x24, 4, 0x5f, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_368"}, {Text + 8, "nd_fixture_369"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("edi = "), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("esi = "), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("ebx = "), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\"ret\")"), std::string::npos);
  EXPECT_NE(Page.Text.find("Stack pointer at RET"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 5u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 7);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, QuotesAnIndirectEntryCallWithContradictoryCleanup) {
  // The entry call is complete. Its continuation needs a negative
  // cleanup, so neither its argument list nor a C return is supported.
  auto Image =
      stackFixture({0xff, 0x53, 8, 0x83, 0xc4, 2, 0xc3, 0xff, 0xd1, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_332"}, {Text + 7, "nd_fixture_333"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xFF, 0x53, 0x8\")"),
            std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_TRUE(View.Functions.back().LeftOut.empty());
  EXPECT_EQ(View.Functions.back().Text.find("Partial listing."),
            std::string::npos);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("take off the stack does not"), std::string::npos);

  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const auto Writable = fasttest::decompile(Image, Entries);
  EXPECT_TRUE(leftOut(Writable, "nd_fixture_332")) << Writable;
  EXPECT_EQ(Writable.find("__asm__"), std::string::npos);
}

TEST(FastX86Windows, ShowsACopiedReturnWordOverASavedRegister) {
  // Save ESI, copy the incoming word to the stack and reload ESI.
  // Pushing EDI instead supplies no proof of a copied return word.
  const auto Image = stackFixture(
      {0x56, 0x8b, 0x74, 0x24, 4, 0x56, 0x8b, 0x74, 0x24, 4, 0xc2, 8, 0,
       0x56, 0x8b, 0x74, 0x24, 4, 0x57, 0x8b, 0x74, 0x24, 4, 0xc2, 8, 0});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_336"}, {Text + 13, "nd_fixture_337"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("return_address"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\"ret 8\")"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("Stack pointer at RET"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 5u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 10);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsAnArgumentRegisterReassignedAfterItsOwnSave) {
  // ECX is saved before a different incoming register replaces it.
  // Saving a different register cannot show that same exchange.
  const auto Image =
      stackFixture({0x51, 0x89, 0xf1, 0xff, 0xd2, 0x83, 0xc4, 6, 0xc3, 0x50,
                    0x89, 0xf1, 0xff, 0xd2, 0x83, 0xc4, 6, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_338"}, {Text + 9, "nd_fixture_339"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("ecx = esi;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("(*edx)"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 1);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsAVolatileSourceWhenItsDestinationWasSaved) {
  // The value of eax at this point is its incoming value. The second
  // function saves ebx, so it lacks the same evidence about ecx.
  const auto Image =
      stackFixture({0x51, 0x89, 0xc1, 0xff, 0xd2, 0x83, 0xc4, 8, 0xc3, 0x53,
                    0x89, 0xc1, 0xff, 0xd2, 0x83, 0xc4, 8, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_375"}, {Text + 9, "nd_fixture_376"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("ecx = eax;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("(*edx)"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 1);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, IdentifiesACopiedReturnWordBelowAnotherSave) {
  // Save edi, read the incoming word, push esi and that word, restore edi.
  // In the second function esi is on top instead.
  const auto Image =
      stackFixture({0x57, 0x8b, 0x7c, 0x24, 4,    0x56, 0x57, 0x8b, 0x7c, 0x24,
                    8,    0xc2, 12,   0,    0x57, 0x8b, 0x7c, 0x24, 4,    0x57,
                    0x56, 0x8b, 0x7c, 0x24, 8,    0xc2, 12,   0});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_377"}, {Text + 14, "nd_fixture_378"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("return_address"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\"ret 12\")"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 6u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 11);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsTheIncomingWordBeforeAnUnbalancedDirectCall) {
  // mov esi, [esp]. The direct target cannot establish a return.
  const auto Image = stackFixture(
      {0x8b, 0x34, 0x24, 0xe8, 2, 0, 0, 0, 0xc9, 0xc3, 0x53, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_379"}, {Text + 10, "nd_fixture_380"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("esi = return_address;"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("takes off the stack is not known"),
            std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("nd_fixture_380("), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsAnExplicitStackAdvanceBeforeAMutableReturn) {
  auto Image = stackFixture(
      {0x8d, 0x64, 0x24, 8, 0x8d, 0x64, 0x24, 4, 0xc2, 4, 0, 0x5f, 0xc3});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_381"}, {Text + 11, "nd_fixture_382"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find("stack pointer advanced by 12 bytes"),
            std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("stack pointer at the return"), std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 4);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsTheReturnWordAcrossAnExplicitStackAdvance) {
  // The load still names the entry word. The adjustment describes
  // only the caller, and gives no information about the callee.
  const auto Image = stackFixture({0x8b, 0x34, 0x24, 0x8d, 0x64, 0x24, 8, 0xe8,
                                   2, 0, 0, 0, 0xc9, 0xc3, 0x53, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_383"}, {Text + 14, "nd_fixture_384"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("esi = return_address;"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("stack pointer advanced by 8 bytes"),
            std::string::npos);
  EXPECT_NE(Page.Text.find("takes off the stack is not known"),
            std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("nd_fixture_384("), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_EQ(Page.Instructions.back().first, Text + 3);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsTheIncomingWordInARegisterSavedAtTheTop) {
  // EDI has its own save at the top, above a second saved word.
  // The second load targets a register saved in neither slot.
  const auto Image =
      stackFixture({0x56, 0x57, 0x8b, 0x7c, 0x24, 8, 0xc2, 8, 0, 0x56, 0x57,
                    0x8b, 0x5c, 0x24, 8, 0xc2, 8, 0});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_385"}, {Text + 9, "nd_fixture_386"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("edi = return_address;"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\"ret 8\")"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 6);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsOnlyTheProvedReturnCopyInWritableCode) {
  // Preserve the stores when the copied address is on top and the
  // original register is restored. A different top word cannot do this.
  auto Image = stackFixture(
      {0x53, 0x8b, 0x5c, 0x24, 4, 0x53, 0x8b, 0x5c, 0x24, 4, 0xc2, 8, 0,
       0x53, 0x8b, 0x5c, 0x24, 4, 0x57, 0x8b, 0x5c, 0x24, 4, 0xc2, 8, 0});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_387"}, {Text + 13, "nd_fixture_388"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("return_address"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("stack pointer at the return"), std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 6);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsAnIncomingArgumentStoredAlongsideASavedWord) {
  // One complete incoming argument next to a save leaves a known
  // store. Replacing it with a second preserved register does not.
  const auto Image =
      stackFixture({0x56, 0x51, 0xff, 0xd0, 0x83, 0xc4, 10, 0xc3, 0x56, 0x57,
                    0xff, 0xd0, 0x83, 0xc4, 10, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_389"}, {Text + 8, "nd_fixture_390"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = ecx;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("(*eax)"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 1);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsBothIncomingStoresAndTheIndirectMemoryCall) {
  // Replace the register call with a read through a register. Both the
  // incoming word and the immutable call survive the cleanup conflict.
  auto Image = stackFixture({0x56, 0x51, 0xff, 0x50, 8, 0x83, 0xc4, 10, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_403"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = ecx;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("Indirect call. Incomplete path"),
            std::string::npos);
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 2);

  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const auto Out = fasttest::decompile(Image, Entries);
  EXPECT_NE(Out.find(" = ecx;"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__asm__"), std::string::npos);
}

TEST(FastX86Windows, PreservesAFullArgumentCopyBeforeAnImpossibleCleanup) {
  const auto Image =
      stackFixture({0x89, 0xd9, 0xff, 0xd2, 0x83, 0xc4, 2,    0xc3, 0x88,
                    0xd9, 0xff, 0xd2, 0x83, 0xc4, 2,    0xc3, 0x89, 0xd9,
                    0x89, 0xc1, 0xff, 0xd2, 0x83, 0xc4, 2,    0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image,
                                   {{Text, "nd_fixture_391"},
                                    {Text + 8, "nd_fixture_392"},
                                    {Text + 16, "nd_fixture_393"}},
                                   View)));
  ASSERT_EQ(View.Functions.size(), 3u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("ecx = ebx;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("(*edx)"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions[1].LeftOut.empty());
  EXPECT_FALSE(View.Functions[2].LeftOut.empty());
}

TEST(FastX86Windows, LocatesTheReturnWordReadBetweenStackAdjustments) {
  const auto Image = stackFixture({0x8d, 0x64, 0x24, 4,    0x8b, 0x74, 0x24,
                                   0xfc, 0x8d, 0x64, 0x24, 8,    0xe8, 2,
                                   0,    0,    0,    0xc9, 0xc3, 0x53, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_394"}, {Text + 19, "nd_fixture_395"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("esi = return_address;"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("stack pointer advanced by 12 bytes"),
            std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("nd_fixture_395("), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_TRUE(llvm::any_of(Page.Lines,
                           [](const auto &L) { return L.second == Text + 4; }));
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, ChecksTheExactRelocationExtentAtAMachineReturn) {
  auto Image = stackFixture({0, 0, 0, 0, 0x5f, 0xc3, 0x51, 0xc2, 4, 0});
  Image.Entry = Text + 4;
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text + 4, "nd_fixture_396"}, {Text + 6, "nd_fixture_397"}};
  // A HIGHLOW field ends immediately before the POP. Neither instruction
  // of the first path nor the PUSH on the second path is part of it.
  Image.BaseRelocations.push_back({Text, 3});
  const auto Out = fasttest::decompile(Image, Entries);
  const auto Pop = functionText(Out, "nd_fixture_396");
  EXPECT_NE(Pop.find("__asm__(\"ret\")"), std::string::npos) << Out;
  EXPECT_NE(Pop.find("Stack pointer at RET"), std::string::npos) << Out;
  EXPECT_EQ(Pop.find("\n    return "), std::string::npos);
  EXPECT_NE(functionText(Out, "nd_fixture_397").find("__asm__(\"ret 4\")"),
            std::string::npos)
      << Out;

  Image.BaseRelocations.front().Address = Text + 2;
  const auto Crossing = fasttest::decompile(Image, Entries);
  EXPECT_TRUE(leftOut(Crossing, "nd_fixture_396")) << Crossing;
  Image.BaseRelocations.front().Address = Text + 5;
  const auto Overlap = fasttest::decompile(Image, Entries);
  EXPECT_EQ(Overlap.find("__asm__"), std::string::npos) << Overlap;
}

TEST(FastX86Windows, QuotesADirectEntryCallToADisplacedCallee) {
  // The target pushes a word and returns through it. The entry call
  // has a known destination even though LEAVE cannot prove its cleanup.
  auto Image = stackFixture({0xe8, 2, 0, 0, 0, 0xc9, 0xc3, 0x53, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_398"}, {Text + 7, "nd_fixture_399"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find("__asm__(\"call 0x401007\")"), std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find(".byte"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());

  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const auto Writable = fasttest::decompile(Image, Entries);
  EXPECT_TRUE(leftOut(Writable, "nd_fixture_398")) << Writable;
}

TEST(FastX86Windows, RejectsAnUnmappedTableWithoutInventingCases) {
  // CMP EAX,2 / JA default / JMP [EAX*4+0x402000]. No table bytes.
  const auto Image = stackFixture(
      {0x83, 0xf8, 2, 0x77, 7, 0xff, 0x24, 0x85, 0, 0x20, 0x40, 0, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_93"}};
  const auto Output = fasttest::decompile(Image, Entries);
  EXPECT_TRUE(leftOut(Output, "nd_fixture_93")) << Output;
  EXPECT_NE(Output.find("jump table at"), std::string::npos) << Output;
  EXPECT_EQ(Output.find("case "), std::string::npos) << Output;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("computed jump"), std::string::npos) << Walk;
}

TEST(FastX86Windows, DropsACaseThatInvalidatesItsOwnIndexGuard) {
  // The first visit is guarded. Case zero replaces EAX and jumps
  // straight back to the dispatch, bypassing CMP on the second visit.
  auto Image = stackFixture({0x83, 0xf8, 1, 0x77, 12, 0xff, 0x24, 0x85, 0, 0x20,
                             0x40, 0, 0x89, 0xc8, 0xeb, 0xf5, 0xc3, 0xc3});
  Image.LoadsAtLinkAddress = true;
  const uint8_t Table[] = {0x0c, 0x10, 0x40, 0, 0x10, 0x10, 0x40, 0};
  fasttest::mapBytes(Image, ".data", 0x402000, SegmentFlags::Readable,
                     std::begin(Table), std::end(Table));
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_374"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("goto *"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("jump table"), std::string::npos) << Page.Text;
  EXPECT_EQ(Page.Text.find("case "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions[2].first, Text + 5);
  EXPECT_EQ(Page.Instructions.back().first, Text + 17);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("computed jump"), std::string::npos) << Walk;

  // Returning from the case leaves the guard intact.
  Image.Segments.front().Data[12] = 0xc3;
  const auto Fixed = fasttest::decompile(Image, Entries);
  EXPECT_NE(Fixed.find("case 0:"), std::string::npos) << Fixed;
  EXPECT_NE(Fixed.find("case 1:"), std::string::npos) << Fixed;
}

TEST(FastX86Windows, KeepsAMappedDispatchWithoutAssumingTableContents) {
  // A guard can bound a writable table without proving either destination.
  auto Image = stackFixture({0x83, 0xf8, 1, 0x77, 7, 0xff, 0x24, 0x85, 0, 0x20,
                             0x40, 0, 0xb8, 7, 0, 0, 0, 0xc3});
  const uint8_t Slots[] = {0x0c, 0x10, 0x40, 0, 0x0c, 0x10, 0x40, 0};
  fasttest::mapBytes(Image, ".data", 0x402000,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slots), std::end(Slots));
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_109"}};
  const auto Output = fasttest::decompile(Image, Entries);
  ASSERT_FALSE(leftOut(Output, "nd_fixture_109")) << Output;
  EXPECT_NE(Output.find("goto *"), std::string::npos) << Output;
  EXPECT_NE(Output.find("unverified jump table entry at"), std::string::npos)
      << Output;
  EXPECT_NE(Output.find("return 7;"), std::string::npos) << Output;
  EXPECT_EQ(Output.find("case "), std::string::npos);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("computed jump"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsADirectCallBeforeAnUnplacedReturn) {
  // The callee returns normally. Loading ESP from memory afterwards
  // leaves the destination of the following RET unknown.
  const auto Image = stackFixture(
      {0xe8, 3, 0, 0, 0, 0x8b, 0x21, 0xc3, 0xb8, 7, 0, 0, 0, 0xc3});
  const auto Output = fasttest::decompile(
      Image, {{Text, "nd_fixture_110"}, {Text + 8, "nd_fixture_111"}});
  ASSERT_FALSE(leftOut(Output, "nd_fixture_110")) << Output;
  const auto Caller = functionText(Output, "nd_fixture_110");
  EXPECT_NE(Caller.find("nd_fixture_111("), std::string::npos) << Output;
  EXPECT_NE(Caller.find("Stack pointer at RET"), std::string::npos) << Output;
  EXPECT_EQ(Caller.find("return 7;"), std::string::npos);
}

TEST(FastX86Windows, ListsAnOpaqueFloatingPopAtAnEntryBoundary) {
  // FCOMPP requires two values, more than the entry argument can supply.
  // Its successor cannot prove the incoming depth.
  const auto Image = stackFixture({0xde, 0xd9, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_301"}, {Text + 2, "nd_fixture_302"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Floating stack not modeled"), std::string::npos);
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xDE, 0xD9\")"), std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("long double"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsAnOpaqueExchangeBeforeASeparateEntry) {
  // FXCH ST(2) changes the bank passed on to the next entry. An
  // isolated exchange followed by a return supplies no such evidence.
  const auto Image = stackFixture({0xd9, 0xca, 0xd9, 0xca, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_305"}, {Text + 2, "nd_fixture_306"}});
  ASSERT_FALSE(leftOut(Out, "nd_fixture_305")) << Out;
  const auto Part = functionText(Out, "nd_fixture_305");
  EXPECT_NE(Part.find("Floating stack not modeled"), std::string::npos);
  EXPECT_NE(Part.find("__asm__(\".byte 0xD9, 0xCA\")"), std::string::npos);
  EXPECT_EQ(Part.find("long double"), std::string::npos);
  EXPECT_TRUE(leftOut(Out, "nd_fixture_306")) << Out;
}

TEST(FastX86Windows, KeepsOpaqueFloatingStoresWithoutAnIntegerComputation) {
  // FLD1 / FXCH ST(2) / FSTP [ECX] / RET. The store has known bytes,
  // but there is no proof of the value it stores or of a floating result.
  const auto Image = stackFixture({0xd9, 0xe8, 0xd9, 0xca, 0xd9, 0x19, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_94"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Floating stack not modeled"), std::string::npos);
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xD9, 0x19\")"), std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("st0"), std::string::npos);
  EXPECT_EQ(Page.Instructions.size(), 4u);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87"), std::string::npos) << Walk;
}

TEST(FastX86Windows, SkipsMutableFloatingInstructionsWithoutReplayingBytes) {
  // Both stores can overwrite the word pushed before the floating stack
  // ran out of inputs. The integer load must not see that old constant.
  auto Image =
      stackFixture({0x6a, 7, 0xd9, 0x1c, 0x24, 0xd9, 0x1c, 0x24, 0x58, 0xc3});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_105"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Floating stack not modeled"), std::string::npos);
  EXPECT_NE(Page.Text.find("Skipped x87/MMX instruction at 0x401002"),
            std::string::npos);
  EXPECT_NE(Page.Text.find("Skipped x87/MMX instruction at 0x401005"),
            std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return 7;"), std::string::npos);
  EXPECT_EQ(Page.Instructions.size(), 5u);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87"), std::string::npos);
}

TEST(FastX86Windows, OpaqueFloatingFallthroughSuppliesNoArgument) {
  // An exchange without a second input falls through to an entry
  // that consumes ST0. The exchange cannot prove that argument.
  const auto Image = stackFixture(
      {0xb8, 7, 0, 0, 0, 0xd9, 0xc9, 0x50, 0xdb, 0x1c, 0x24, 0x58, 0xc3});
  const auto Output = fasttest::decompile(
      Image, {{Text, "nd_fixture_107"}, {Text + 7, "nd_fixture_108"}});
  ASSERT_FALSE(leftOut(Output, "nd_fixture_107")) << Output;
  const auto First = functionText(Output, "nd_fixture_107");
  EXPECT_NE(First.find("Floating stack not modeled"), std::string::npos);
  EXPECT_NE(First.find("x87 argument unavailable on fallthrough"),
            std::string::npos)
      << Output;
  EXPECT_EQ(First.find("nd_fixture_108(st0"), std::string::npos);
}

TEST(FastX86Windows, StopsBeforeAnUnverifiedReturnAfterAnExternalStore) {
  // The store stands on its own. A writable RET at the displaced ESP
  // cannot be quoted as assembly or used as evidence about the caller.
  auto Image = stackFixture({0xc7, 1, 7, 0, 0, 0, 0x50, 0xc3});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Text, "nd_fixture_106"}}, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("stack pointer at the return"), std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 6);
}

TEST(FastX86Windows, DescribesAnEntryThatSharesItsFirstInstruction) {
  // The second entry starts in the immediate and returns zero. Its RET
  // does not end the MOV's path, whose continuation is unknown.
  auto Image = stackFixture({0xb8, 0x31, 0xc0, 0xc3, 0x90, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_340"}, {Text + 1, "nd_fixture_341"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("File decodes as mov eax,"), std::string::npos);
  EXPECT_NE(Page.Text.find("Incomplete path"), std::string::npos);
  EXPECT_NE(Page.Text.find("runs into the function at"), std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  const auto &Other = View.Functions.back();
  EXPECT_NE(Other.Text.find("return 0;"), std::string::npos) << Other.Text;
  ASSERT_EQ(Other.Instructions.size(), 2u);
  EXPECT_EQ(Other.Instructions.front().first, Text + 1);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos) << Walk;

  // An applied absolute address may be quoted only when the complete
  // operand agrees with the bytes. The shared entry still owns its path.
  constexpr va_t Target = 0x90c3c031;
  const uint8_t Data[] = {0};
  fasttest::mapBytes(Image, ".data", Target, SegmentFlags::Readable, Data,
                     Data + 1);
  Image.DataAddressRelocOperands[Text + 1] = {Target, Target, 4, Target};
  const auto Applied = fasttest::decompile(Image, Entries);
  EXPECT_FALSE(leftOut(Applied, "nd_fixture_340")) << Applied;
  const auto First = functionText(Applied, "nd_fixture_340");
  EXPECT_NE(First.find("File decodes as mov eax,"), std::string::npos);
  EXPECT_EQ(First.find("__asm__"), std::string::npos);
  EXPECT_EQ(First.find("return "), std::string::npos);
  Image.DataAddressRelocOperands[Text + 1].EncodedValue ^= 1;
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_340"));
  Image.DataAddressRelocOperands.clear();
  Image.DataAddressRelocOperands[Text + 2] = {Target, Target, 4, Target};
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_340"));
  Image.DataAddressRelocOperands.clear();

  Image.UnappliedCodeRelocations.emplace(Text + 1, 4);
  const auto Unresolved = fasttest::decompile(Image, Entries);
  EXPECT_TRUE(leftOut(Unresolved, "nd_fixture_340")) << Unresolved;
  EXPECT_EQ(Unresolved.find("File decodes as mov"), std::string::npos);
}

TEST(FastX86Windows, DescribesAnUnliftedEntryWithoutOwningSharedBytes) {
  // VMCALL overlaps a second entry at ADD ECX,EAX.
  auto Image = stackFixture({0x0f, 0x01, 0xc1, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_342"}, {Text + 1, "nd_fixture_343"}};
  const auto Out = fasttest::decompile(Image, Entries);
  ASSERT_FALSE(leftOut(Out, "nd_fixture_342")) << Out;
  const auto First = functionText(Out, "nd_fixture_342");
  EXPECT_NE(First.find("File decodes as vmcall"), std::string::npos);
  EXPECT_NE(First.find("unlifted instruction"), std::string::npos);
  EXPECT_NE(First.find("runs into the function at"), std::string::npos);
  EXPECT_EQ(First.find("__asm__"), std::string::npos);
  EXPECT_FALSE(leftOut(Out, "nd_fixture_343"));

  Image.DataAddressRelocOperands[Text + 2] = {Text, Text, 4, Text};
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_342"));
}

TEST(FastX86Windows, StopsBeforeAnUnliftedInstructionCrossingAnotherEntry) {
  // MOV EAX,7 / VMCALL. A separate entry starts inside the last instruction.
  const auto Image = stackFixture({0xb8, 7, 0, 0, 0, 0x0f, 0x01, 0xc1, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_95"}, {Text + 6, "nd_fixture_96"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("eax = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("unlifted instruction"), std::string::npos);
  EXPECT_NE(Page.Text.find("runs into the function at"), std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos) << Walk;
}

TEST(FastX86Windows, AnchorsAnEmptyPrefixAtTheLastDecodedInstruction) {
  // NOPs have no printed assignments. The crossing VMCALL owns no bytes.
  const auto Image = stackFixture({0x90, 0x90, 0x0f, 1, 0xc1, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_99"}, {Text + 3, "nd_fixture_100"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 1);
  ASSERT_EQ(Page.Lines.size(), 1u);
  EXPECT_EQ(Page.Lines.front().second, Text + 1);
  EXPECT_NE(Page.Text.find("Incomplete path"), std::string::npos);
}

TEST(FastX86Windows, KeepsTheLocalStoreAcrossTwoIndependentFailures) {
  // One arm jumps into shared code. The other makes an external store
  // before a call whose cleanup could not restore the stack.
  const auto Image = stackFixture({0x85, 0xc9, 0x74, 14,   0xc7, 1,    7,
                                   0,    0,    0,    0x52, 0xff, 0xd2, 0x83,
                                   0xc4, 2,    0xc3, 0xc3, 0x31, 0xc0, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_97"}, {Text + 17, "nd_fixture_98"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find(" = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_NE(Page.Text.find("shared continuation at"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 10);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("take off the stack does not"), std::string::npos);
}

TEST(FastX86Windows, StopsOnlyAtAnUnprovedSharedContinuation) {
  // TEST / JZ into the next body's interior. The local path returns 7.
  // FXCH ST(1) in the shared suffix needs an unavailable second value.
  std::vector<uint8_t> Code{0x85, 0xc9, 0x74, 7,    0xb8, 7,    0,
                            0,    0,    0xc3, 0xc3, 0xd9, 0xc9, 0xc3};
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_46"}, {Text + 10, "nd_fixture_47"}};
  const auto Image = stackFixture(Code);
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &F = View.Functions.front();
  EXPECT_TRUE(F.LeftOut.empty()) << F.LeftOut;
  EXPECT_NE(F.Text.find("shared continuation at 0x40100B"), std::string::npos)
      << F.Text;
  EXPECT_NE(F.Text.find("x87 register stack"), std::string::npos) << F.Text;
  EXPECT_NE(F.Text.find("return 7;"), std::string::npos) << F.Text;
  EXPECT_EQ(F.Instructions.size(), 4u);
  EXPECT_EQ(View.Functions.back().Text.find("shared continuation"),
            std::string::npos);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87 register stack"), std::string::npos) << Walk;
  // A valid shared suffix still participates in the original full walk.
  Code[11] = 0x31;
  Code[12] = 0xc0;
  const auto Full = fasttest::decompile(stackFixture(Code), Entries);
  EXPECT_EQ(Full.find("shared continuation"), std::string::npos) << Full;
  EXPECT_NE(Full.find("0 left out"), std::string::npos) << Full;
}

TEST(FastX86Windows, AnchorsAnOpenContinuationAtTheActualJump) {
  // JMP past a separate RET into a suffix with an invalid floating input.
  const auto Image = stackFixture({0xeb, 1, 0xc3, 0xd9, 0xc9, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_48"}, {Text + 2, "nd_fixture_49"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &F = View.Functions.front();
  ASSERT_TRUE(F.LeftOut.empty()) << F.LeftOut;
  EXPECT_NE(F.Text.find("goto *0x401003;"), std::string::npos) << F.Text;
  ASSERT_EQ(F.Instructions.size(), 1u);
  ASSERT_EQ(F.Lines.size(), 1u);
  EXPECT_EQ(F.Instructions.front().first, Text);
  EXPECT_EQ(F.Lines.front().second, Text);
  EXPECT_EQ(F.Instructions.front().second, F.Lines.front().first);
}

TEST(FastX86Windows, KeepsTheUnverifiedReturnOnlyOnItsOwnPath) {
  // One arm returns seven. The other pushes a register before RET 8.
  auto Image = stackFixture(
      {0x85, 0xc9, 0x74, 6, 0xb8, 7, 0, 0, 0, 0xc3, 0x50, 0xc2, 8, 0});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_36"}};
  const auto Output = fasttest::decompile(Image, Entries);
  EXPECT_NE(Output.find("Partial listings: 1"), std::string::npos) << Output;
  EXPECT_NE(Output.find("return 7;"), std::string::npos) << Output;
  EXPECT_NE(Output.find("__asm__(\"ret 8\"); // Incomplete path"),
            std::string::npos)
      << Output;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos)
      << Walk;
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_36"));
}

TEST(FastX86Windows,
     ListsAnEpilogueUsingTheIncomingFrameWithoutInferringCleanup) {
  // MOV ESP, EBP / POP EBP / RET 8 and its LEAVE / RET counterpart.
  const auto Image =
      stackFixture({0x8b, 0xe5, 0x5d, 0xc2, 8, 0, 0xc9, 0xc3, 0x8b, 0xe1, 0x5d,
                    0xc3, 0x55, 0x8b, 0xec, 0xc9, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_50"},
      {Text + 6, "nd_fixture_51"},
      {Text + 8, "nd_fixture_52"},
      {Text + 12, "nd_fixture_53"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 4u);
  for (unsigned I : {0u, 1u}) {
    const auto &Page = View.Functions[I];
    ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
    EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
    EXPECT_NE(Page.Text.find(I ? "__asm__(\"ret\")" : "__asm__(\"ret 8\")"),
              std::string::npos)
        << Page.Text;
    ASSERT_EQ(Page.Instructions.size(), I ? 2u : 3u);
    EXPECT_EQ(Page.Instructions.back().first, Text + (I ? 7 : 3));
  }
  EXPECT_FALSE(View.Functions[2].LeftOut.empty());
  EXPECT_TRUE(View.Functions[3].LeftOut.empty());
  EXPECT_EQ(View.Functions[3].Text.find("Partial listing."), std::string::npos);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return at 0x401003"),
            std::string::npos)
      << Walk;
}

TEST(FastX86Windows, KeepsTheOtherArmWhenTheLocalFloatingStackIsEmpty) {
  // TEST / JZ. Only the taken block tries to read the absent ST(1).
  const auto Image = stackFixture({0x85, 0xc9, 0x74, 6, 0xb8, 7, 0, 0, 0, 0xc3,
                                   0xd9, 0xc9, 0xc3, 0xd9, 0xc9, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_54"}, {Text + 13, "nd_fixture_55"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions[0];
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find("x87 register stack"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("return 7;"), std::string::npos) << Page.Text;
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 9);
  EXPECT_FALSE(View.Functions[1].LeftOut.empty());
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos) << Walk;
}

TEST(FastX86Windows, StopsBeforeABlockedCallOnOneArmAndRejectsAnEmptyListing) {
  // The direct callee pushes a register before returning. Only the
  // fallthrough arm has a provable way back to the caller.
  const auto Image = stackFixture(
      {0x55, 0x8b, 0xec, 0x85, 0xc0, 0x74, 7, 0xb8, 7,    0,    0,   0,
       0xc9, 0xc3, 0xe8, 2,    0,    0,    0, 0xc9, 0xc3, 0x50, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_56"}, {Text + 21, "nd_fixture_57"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find(
                "what the call at 0x40100E takes off the stack is not known"),
            std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("return 7;"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 7u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 13);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
  // A jump to an unreadable floating operand has no independent exit.
  const auto Straight = stackFixture({0xeb, 1, 0x90, 0xd9, 0xc9, 0xc3});
  EXPECT_TRUE(leftOut(fasttest::decompile(Straight, {{Text, "nd_fixture_58"}}),
                      "nd_fixture_58"));
}

TEST(FastX86Windows, StopsAtIncompatibleFloatingDepthsOnlyWhenAnotherArmExits) {
  // One path returns seven. Two others reach the same RET with zero
  // and one floating values respectively.
  const auto Image = stackFixture({0x85, 0xc9, 0x74, 6, 0xb8, 7, 0, 0, 0, 0xc3,
                                   0x85, 0xc0, 0x74, 2, 0xd9, 0xe8, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_59"}};
  const auto Output = fasttest::decompile(Image, Entries);
  EXPECT_NE(Output.find("Partial listings: 1"), std::string::npos) << Output;
  EXPECT_NE(Output.find("return 7;"), std::string::npos) << Output;
  EXPECT_NE(Output.find("where paths meet at 0x401010"), std::string::npos)
      << Output;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("where paths meet"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsIntegerWorkAcrossAnUnprovedFloatingCall) {
  // FLD1 / CALL EDX / MOV EAX,7 / RET. The transfer need not consume ST0.
  const auto Image =
      stackFixture({0xd9, 0xe8, 0xff, 0xd2, 0xb8, 7, 0, 0, 0, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_60"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("x87 stack holds 1 value"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xD9, 0xE8\")"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("return 7;"), std::string::npos) << Page.Text;
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_EQ(Page.Instructions.back().first, Text + 9);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87 stack holds 1 value"), std::string::npos) << Walk;
}

TEST(FastX86Windows, ResolvedRegisterCallCannotReadAnUnplacedTop) {
  // Only evaluation resolves the destination in EDX. The target consumes
  // ST0, but the caller has already lost its floating register numbering.
  const auto Image =
      stackFixture({0xd9, 0xe8, 0xba, 0x0a, 0x10, 0x40, 0, 0xff, 0xd2, 0xc3,
                    0x50, 0xdb, 0x1c, 0x24, 0x58, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_67"}, {Text + 10, "nd_fixture_68"}});
  const auto Caller = functionText(Out, "nd_fixture_67");
  EXPECT_NE(Caller.find("nd_fixture_68(__unknown_st0()"), std::string::npos)
      << Out;
  EXPECT_EQ(Caller.find("nd_fixture_68(st0"), std::string::npos) << Out;
}

TEST(FastX86Windows, FloatingStoreInvalidatesThePreviousFrameWord) {
  // PUSH 7 / FSTP [ESP] / FSTP [ESP] / POP EAX / RET. The second
  // pop cannot read a second incoming floating argument.
  const auto Image =
      stackFixture({0x6a, 7, 0xd9, 0x1c, 0x24, 0xd9, 0x1c, 0x24, 0x58, 0xc3});
  const auto Out = fasttest::decompile(Image, {{Text, "nd_fixture_61"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_61")) << Out;
  EXPECT_NE(Out.find("__asm__(\".byte 0xD9, 0x1C, 0x24\")"), std::string::npos)
      << Out;
  EXPECT_EQ(Out.find("return 7;"), std::string::npos) << Out;
}

TEST(FastX86Windows, KeepsAReturnPastTheIncomingAddressAsMachineCode) {
  // POP ECX / MOV EAX,7 / RET 4. The word above the entry does not
  // prove a return to the caller or an argument cleanup.
  const auto Image = stackFixture({0x59, 0xb8, 7, 0, 0, 0, 0xc2, 4, 0});
  const auto Out = fasttest::decompile(Image, {{Text, "nd_fixture_62"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_62")) << Out;
  EXPECT_NE(Out.find("__asm__(\"ret 4\")"), std::string::npos) << Out;
  EXPECT_NE(Out.find("Stack pointer at RET"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("return 7;"), std::string::npos) << Out;
}

TEST(FastX86Windows, KeepsTheStoreBeforeACallWithNoProvedContinuation) {
  // MOV [ECX],7 / PUSH EBP / MOV EBP,ESP / CALL / LEAVE / RET.
  // The callee pushes a register and returns through that word.
  const auto Image = stackFixture({0xc7, 1, 7, 0, 0, 0, 0x55, 0x89, 0xe5, 0xe8,
                                   2, 0, 0, 0, 0xc9, 0xc3, 0x50, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_63"}, {Text + 16, "nd_fixture_64"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("takes off the stack is not known"),
            std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("nd_fixture_64("), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 7);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, ConflictingCleanupDoesNotEraseAnIndependentReturn) {
  // TEST / JZ. One arm returns seven. On the other, an unknown call
  // would have to pop two bytes to balance a four-byte stack word.
  const auto Image = stackFixture({0x85, 0xc9, 0x74, 6, 0xb8, 7, 0, 0, 0, 0xc3,
                                   0x50, 0xff, 0xd2, 0x83, 0xc4, 2, 0xc3});
  const auto Out = fasttest::decompile(Image, {{Text, "nd_fixture_65"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_65")) << Out;
  EXPECT_NE(Out.find("return 7;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("take off the stack does not"), std::string::npos) << Out;
  EXPECT_NE(Out.find("Partial listings: 1"), std::string::npos) << Out;
}

TEST(FastX86Windows, FindsTheIncomingFloatingValueUnderALocalPush) {
  // PUSH EAX / FLD1 / FADDP ST1,ST0 / FISTP [ESP] / POP EAX / RET.
  // Exactly one incoming value makes every read and the exit balance.
  const auto Image = stackFixture(
      {0x50, 0xd9, 0xe8, 0xde, 0xc1, 0xdb, 0x1c, 0x24, 0x58, 0xc3});
  const auto Out = fasttest::decompile(Image, {{Text, "nd_fixture_66"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_66")) << Out;
  EXPECT_NE(Out.find("long double st0"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("Partial listing."), std::string::npos) << Out;
}

TEST(FastX86Windows, ExposesAComputedRegisterBeforeADisplacedReturn) {
  // PUSH ECX / MOV EAX,7 / RET. The machine transfers through the
  // pushed value. The assignment is visible without claiming a C return.
  const auto Image = stackFixture({0x51, 0xb8, 7, 0, 0, 0, 0xc3, 0x51, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_69"}, {Text + 7, "nd_fixture_70"}});
  const auto Computed = functionText(Out, "nd_fixture_69");
  EXPECT_NE(Computed.find("eax = 7;"), std::string::npos) << Out;
  EXPECT_NE(Computed.find("__asm__(\"ret\")"), std::string::npos) << Out;
  EXPECT_EQ(Computed.find("return 7;"), std::string::npos) << Out;
  EXPECT_TRUE(leftOut(Out, "nd_fixture_70")) << Out;
}

TEST(FastX86Windows, KeepsARegisterWriteBeforeAnUnbalancedCall) {
  // PUSH EBP / MOV EBP,ESP / MOV EAX,7 / CALL / LEAVE / RET.
  // The callee returns through an unplaced word. Only the prefix is live.
  const auto Image = stackFixture({0x55, 0x89, 0xe5, 0xb8, 7, 0, 0, 0, 0xe8, 2,
                                   0, 0, 0, 0xc9, 0xc3, 0x51, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_71"}, {Text + 15, "nd_fixture_72"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("eax = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("takes off the stack is not known"),
            std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("nd_fixture_72("), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 3);
  EXPECT_TRUE(llvm::any_of(
      Page.Lines, [](const auto &Line) { return Line.second == Text + 3; }));
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsBothReasonsWhenAFloatingCallCannotBalance) {
  // FLD1 / MOV EDX,7 / CALL ECX / ADD ESP,2 / RET. Even with the
  // floating bank opaque, no word cleanup can establish the return.
  const auto Image = stackFixture(
      {0xd9, 0xe8, 0xba, 7, 0, 0, 0, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Text, "nd_fixture_76"}}, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Floating stack not modeled"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xD9, 0xE8\")"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("edx = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("return "), std::string::npos) << Page.Text;
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 2);
}

TEST(FastX86Windows, KeepsExternalStoresWhenCleanupConflicts) {
  // MOV [ECX],7 / PUSH EDX / CALL EDX / ADD ESP,2 / RET.
  // The store is observable even if the listing stops before the call.
  const auto Image = stackFixture(
      {0xc7, 1, 7, 0, 0, 0, 0x52, 0xff, 0xd2, 0x83, 0xc4, 2, 0xc3});
  const auto Out = fasttest::decompile(Image, {{Text, "nd_fixture_77"}});
  EXPECT_NE(Out.find(" = 7;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("take off the stack does not"), std::string::npos) << Out;
  EXPECT_NE(Out.find("Partial listings: 1"), std::string::npos) << Out;
}

TEST(FastX86Windows, KeepsARegisterTransferWithAnExplicitStackAdjustment) {
  // PUSH EDI / RET 12 transfers through EDI and moves ESP above its
  // entry position. The immediate says nothing about a caller's arguments.
  auto Image = stackFixture({0x57, 0xc2, 12, 0, 0x57, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_344"}, {Text + 4, "nd_fixture_345"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("edi"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\"ret 12\")"), std::string::npos);
  EXPECT_NE(Page.Text.find("Stack pointer at RET"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 1);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos);

  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_344"));
}

TEST(FastX86Windows, KeepsLiteralWordsBeforeAnImpossibleCleanup) {
  // Two known frame stores precede the call. Neither gives its cleanup.
  const auto Image =
      stackFixture({0x6a, 7, 0x6a, 9, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3, 0x53,
                    0x57, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_346"}, {Text + 10, "nd_fixture_347"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find(" = 9;"), std::string::npos);
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("(*ecx)"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 2);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsALiteralInsideALongerRunBeforeACleanupConflict) {
  // Two register saves, a literal and another save. The second
  // entry leaves only register saves before the same impossible call.
  const auto Image = stackFixture({0x56, 0x57, 0x6a, 9,    0x53, 0xff, 0xd1,
                                   0x83, 0xc4, 18,   0xc3, 0x56, 0x57, 0x55,
                                   0x53, 0xff, 0xd1, 0x83, 0xc4, 18,   0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_370"}, {Text + 11, "nd_fixture_371"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = 9;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("(*ecx)"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 4);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsTheIndirectMemoryReadAtAConflictingCleanup) {
  // PUSH ESI / PUSH EDI / CALL [EAX+8]. Quoting this call must not
  // assert which words it consumes or that the continuation is valid.
  auto Image = stackFixture({0x56, 0x57, 0xff, 0x50, 8, 0x83, 0xc4, 10, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_372"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xFF, 0x50, 0x8\")"),
            std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 2);
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_372"));
}

TEST(FastX86Windows, ShowsALiteralNextToASavedWordBeforeACleanupConflict) {
  // Neither order proves which word, if any, the call would consume.
  const auto Image =
      stackFixture({0x56, 0x6a, 9, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3, 0x6a, 7,
                    0x57, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_363"}, {Text + 9, "nd_fixture_364"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  for (size_t I = 0; I < View.Functions.size(); ++I) {
    const auto &Page = View.Functions[I];
    ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
    EXPECT_NE(Page.Text.find(I ? " = 7;" : " = 9;"), std::string::npos)
        << Page.Text;
    EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
    EXPECT_EQ(Page.Text.find("(*ecx)"), std::string::npos);
    ASSERT_EQ(Page.Instructions.size(), 2u);
    EXPECT_EQ(Page.Instructions.front().first, Page.Entry);
    EXPECT_EQ(Page.Instructions.back().first, Page.Entry + (I ? 2 : 1));
  }
}

TEST(FastX86Windows, KeepsALocalResultPastSeveralIndependentCleanupConflicts) {
  // Each fallthrough pushes a word but discards only two bytes. The final
  // taken path has no calls. Check every cut and every surviving start.
  std::vector<uint8_t> Bytes;
  std::vector<va_t> Starts;
  for (unsigned I = 0; I < 6; ++I) {
    Starts.push_back(Text + Bytes.size());
    Starts.push_back(Text + Bytes.size() + 2);
    Starts.push_back(Text + Bytes.size() + 4);
    Bytes.insert(Bytes.end(),
                 {0x85, 0xc0, 0x74, 7, 0x52, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3});
  }
  Starts.push_back(Text + Bytes.size());
  Starts.push_back(Text + Bytes.size() + 5);
  Bytes.insert(Bytes.end(), {0xb8, 7, 0, 0, 0, 0xc3});
  const auto Image = stackFixture(Bytes);
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Text, "nd_fixture_365"}}, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("return 7;"), std::string::npos) << Page.Text;
  EXPECT_EQ(Page.Text.find("(*ecx)"), std::string::npos);
  EXPECT_EQ(llvm::StringRef(Page.Text).count("take off the stack does not"),
            6u);
  std::vector<va_t> Actual;
  for (const auto &P : Page.Instructions)
    Actual.push_back(P.first);
  EXPECT_EQ(Actual, Starts);
}

TEST(FastX86Windows, KeepsASavedRegisterCalculationBeforeConflictingCleanup) {
  // MOV ESI,[ECX] / CALL EDX / ADD ESP,2 / RET. A copy of the
  // incoming ECX in the same saved register has no independent effect.
  const auto Image =
      stackFixture({0x8b, 0x31, 0xff, 0xd2, 0x83, 0xc4, 2, 0xc3, 0x89, 0xce,
                    0xff, 0xd2, 0x83, 0xc4, 2, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_114"}, {Text + 8, "nd_fixture_115"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("esi = "), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());

  // A saved register alone cannot justify a return through another
  // stack. Only an explicit cutoff should look for such a register.
  const auto StackOnlyFixture = stackFixture({0x8b, 0x31, 0x8b, 0x21, 0xc3});
  EXPECT_TRUE(
      leftOut(fasttest::decompile(StackOnlyFixture, {{Text, "nd_fixture_118"}}),
              "nd_fixture_118"));
}

TEST(FastX86Windows, RetainsAnEarlierBalancedCallAtAConflictingCleanup) {
  // The known callee returns without popping any arguments. Only the
  // second, indirect call is involved in the impossible equation.
  const auto Image =
      stackFixture({0xe8, 6, 0, 0, 0, 0xff, 0xd2, 0x83, 0xc4, 2, 0xc3, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_116"}, {Text + 11, "nd_fixture_117"}});
  const auto Caller = functionText(Out, "nd_fixture_116");
  EXPECT_NE(Caller.find("nd_fixture_117("), std::string::npos) << Out;
  EXPECT_NE(Caller.find("take off the stack does not"), std::string::npos)
      << Out;
  EXPECT_EQ(Caller.find("return "), std::string::npos);
}

TEST(FastX86Windows, LeavesPriorCleanupSymbolicAcrossAStackReset) {
  // PUSH EBP / MOV EBP,ESP / CALL EAX / MOV ESP,EBP / CALL EDX /
  // ADD ESP,2 / RET. The reset separates the first call from the
  // contradictory equation at the second. Its cleanup stays unknown.
  const auto Image = stackFixture({0x55, 0x89, 0xe5, 0xff, 0xd0, 0x89, 0xec,
                                   0xff, 0xd2, 0x83, 0xc4, 2, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Text, "nd_fixture_119"}}, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("stack cleanup unknown"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return "), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 5);
}

TEST(FastX86Windows, PreservesABalancedCallBeforeAnUnverifiableReturn) {
  // CALL a leaf / MOV ESP,[ECX] / RET 8. The caller's return bytes
  // cannot be quoted from a writable section. Its call remains valid.
  auto Image = stackFixture({0xe8, 5, 0, 0, 0, 0x8b, 0x21, 0xc2, 8, 0, 0xc3});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const std::vector<std::pair<va_t, std::string>> Entries = {
      {Text, "nd_fixture_211"}, {Text + 10, "nd_fixture_212"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("nd_fixture_212("), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("stack pointer at the return"), std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 5);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos);
}

TEST(FastX86Windows, KeepsAnIndependentExitWhenTheOtherReturnCannotBeQuoted) {
  // One arm returns seven. The other calls a leaf and then loses the
  // stack origin before the return. Keep both independent effects.
  auto Image = stackFixture({0x85, 0xc9, 0x74, 6, 0xb8, 7, 0, 0, 0, 0xc3, 0xe8,
                             3, 0, 0, 0, 0x8b, 0x21, 0xc3, 0xc3});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_213"}, {Text + 18, "nd_fixture_218"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_213")) << Out;
  EXPECT_NE(functionText(Out, "nd_fixture_213").find("nd_fixture_218("),
            std::string::npos);
  EXPECT_NE(Out.find("return 7;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("stack pointer at the return"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("__asm__"), std::string::npos);
}

TEST(FastX86Windows, KeepsASavedRegisterResultAtAKnownDisplacement) {
  // PUSH EDX / MOV ESI,9 / RET. The location is known to be below
  // entry. In contrast, pushing ESI alone computes no result.
  const auto Image = stackFixture({0x52, 0xbe, 9, 0, 0, 0, 0xc3, 0x56, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_214"}, {Text + 7, "nd_fixture_215"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_214")) << Out;
  EXPECT_NE(Out.find("esi = 9;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("__asm__(\"ret\")"), std::string::npos) << Out;
  EXPECT_TRUE(leftOut(Out, "nd_fixture_215")) << Out;
}

TEST(FastX86Windows, KeepsAStackArgumentLoadAtAConflictingCleanup) {
  // MOV EDX,[ESP+4] / CALL ECX / ADD ESP,2 / RET. Reading the
  // incoming slot does not depend on how much the call would pop.
  // The second entry reads the return slot instead.
  const auto Image =
      stackFixture({0x8b, 0x54, 0x24, 4, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3, 0x8b,
                    0x14, 0x24, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_216"}, {Text + 10, "nd_fixture_217"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_216")) << Out;
  EXPECT_NE(Out.find("edx = "), std::string::npos) << Out;
  EXPECT_NE(Out.find("take off the stack does not"), std::string::npos) << Out;
  EXPECT_TRUE(leftOut(Out, "nd_fixture_217")) << Out;
}

TEST(FastX86Windows, KeepsAnExternalReadPushedBeforeAConflictingCall) {
  // PUSH [EDX] / CALL ECX / ADD ESP,6 / RET. The read is independent
  // of the impossible cleanup. A push of the return word is not.
  const auto Image =
      stackFixture({0xff, 0x32, 0xff, 0xd1, 0x83, 0xc4, 6, 0xc3, 0xff, 0x34,
                    0x24, 0xff, 0xd1, 0x83, 0xc4, 6, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_307"}, {Text + 8, "nd_fixture_308"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("edx"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not"), std::string::npos)
      << Page.Text;
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, StopsEachConflictingArmBeforeItsOwnCall) {
  // TEST ECX,ECX / JZ arm2. Both arms store through EDX, call an
  // unknown target and subtract a non-word amount from ESP.
  const auto Image =
      stackFixture({0x85, 0xc9, 0x74, 12,   0xc7, 2,    7,    0,   0, 0,
                    0xff, 0xd0, 0x83, 0xec, 2,    0xc3, 0xc7, 2,   9, 0,
                    0,    0,    0xff, 0xd1, 0x83, 0xec, 6,    0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Text, "nd_fixture_219"}}, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find(" = 9;"), std::string::npos) << Page.Text;
  const auto First = Page.Text.find("take off the stack does not");
  ASSERT_NE(First, std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("take off the stack does not", First + 1),
            std::string::npos)
      << Page.Text;
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 16);
}

TEST(FastX86Windows, StopsBeforeAnImpossibleSumOfCleanups) {
  // Store through ECX, then require two callees to remove six bytes
  // between them. A whole-word cleanup cannot do this.
  const auto Image = stackFixture(
      {0xc7, 1, 7, 0, 0, 0, 0x83, 0xec, 6, 0xff, 0xd0, 0xff, 0xd2, 0xc3});
  const auto Out = fasttest::decompile(Image, {{Text, "nd_fixture_220"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_220")) << Out;
  EXPECT_NE(Out.find(" = 7;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("take off the stack does not"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("(*eax)"), std::string::npos);
  EXPECT_EQ(Out.find("(*edx)"), std::string::npos);
}

TEST(FastX86Windows, DescribesAWritableEntryWithoutQuotingItsBytes) {
  // Decoding the first instruction in the file proves its extent, not
  // the bytes at run time or a fallthrough to the following MOV.
  auto Image = stackFixture({0x0f, 0x01, 0xc1, 0xb8, 9, 0, 0, 0, 0xc3, 0xe8});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_221"}, {Text + 9, "nd_fixture_222"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("File decodes as vmcall"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("unlifted instruction"), std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return 9;"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 1u);
  EXPECT_EQ(Page.Instructions.front().first, Text);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, KeepsARelocatedTableReferenceAsARuntimeExit) {
  // A HIGHLOW fixup on the JMP displacement identifies the table,
  // but the slots themselves are not authenticated branch destinations.
  auto Image = stackFixture({0x83, 0xf8, 1,    0x77, 7,    0xff, 0x24, 0x85,
                             0x10, 0x10, 0x40, 0,    0xc3, 0xcc, 0xcc, 0xcc,
                             0x0c, 0x10, 0x40, 0,    0x0c, 0x10, 0x40, 0});
  const auto Read = [&] {
    return fasttest::decompile(Image, {{Text, "nd_fixture_223"}});
  };
  EXPECT_TRUE(leftOut(Read(), "nd_fixture_223"));
  Image.BaseRelocations.push_back({Text + 8, 3});
  const auto Out = Read();
  EXPECT_FALSE(leftOut(Out, "nd_fixture_223")) << Out;
  EXPECT_NE(Out.find("unverified jump table entry"), std::string::npos) << Out;
  EXPECT_EQ(Out.find("case 0:"), std::string::npos);
  // Unrelated relocations outside the indexed instruction must not consume
  // the entire budget. A conflicting relocation still invalidates it.
  Image.BaseRelocations.resize(fast::limits::kMaxTableEntryReadWork + 1,
                               {Text + 0x100, 3});
  EXPECT_EQ(Read(), Out);
  Image.BaseRelocations.push_back({Text + 9, 3});
  EXPECT_TRUE(leftOut(Read(), "nd_fixture_223"));
}

TEST(FastX86Windows, KeepsAFrameRegisterArgumentLoadAtAnUnprovedExit) {
  // The first EBP write is an incoming argument load. The second only
  // sets up a frame. Neither sequence justifies a C return or cleanup.
  const auto Image = stackFixture(
      {0x55, 0x8b, 0x6c, 0x24, 8, 0xc2, 4, 0, 0x55, 0x89, 0xe5, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_303"}, {Text + 8, "nd_fixture_304"}};
  const auto Out = fasttest::decompile(Image, Entries);
  ASSERT_FALSE(leftOut(Out, "nd_fixture_303")) << Out;
  const auto Part = functionText(Out, "nd_fixture_303");
  EXPECT_NE(Part.find("ebp = "), std::string::npos) << Part;
  EXPECT_NE(Part.find("__asm__(\"ret 4\")"), std::string::npos) << Part;
  EXPECT_EQ(Part.find("\n    return "), std::string::npos) << Part;
  EXPECT_TRUE(leftOut(Out, "nd_fixture_304")) << Out;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos);
}

TEST(FastX86Windows, KeepsWholeRegisterComputationsAtAStackBoundary) {
  // An external load before a conflicting call and an addition before
  // a displaced RET. A copy from the caller's return slot is neither.
  const auto Image =
      stackFixture({0x8b, 1, 0xff, 0xd2, 0x83, 0xc4, 2, 0xc3, 0x83, 0xc0, 4,
                    0x52, 0xc3, 0x8b, 4, 0x24, 0x52, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image,
                                   {{Text, "nd_fixture_78"},
                                    {Text + 8, "nd_fixture_79"},
                                    {Text + 13, "nd_fixture_80"}},
                                   View)));
  ASSERT_EQ(View.Functions.size(), 3u);
  const auto &Load = View.Functions[0];
  ASSERT_TRUE(Load.LeftOut.empty()) << Load.LeftOut;
  EXPECT_NE(Load.Text.find("eax = "), std::string::npos) << Load.Text;
  EXPECT_NE(Load.Text.find("take off the stack does not"), std::string::npos)
      << Load.Text;
  ASSERT_EQ(Load.Instructions.size(), 1u);
  EXPECT_EQ(Load.Instructions.front().first, Text);
  const auto &Sum = View.Functions[1];
  ASSERT_TRUE(Sum.LeftOut.empty()) << Sum.LeftOut;
  EXPECT_NE(Sum.Text.find(" + 4"), std::string::npos) << Sum.Text;
  EXPECT_NE(Sum.Text.find("__asm__(\"ret\")"), std::string::npos) << Sum.Text;
  EXPECT_FALSE(View.Functions[2].LeftOut.empty());
}

TEST(FastX86Windows, KeepsARegisterBeforeADisplacedMutableReturn) {
  // MOV EAX,7 / POP EBP / RET, then a bare POP EBP / RET. The first
  // assignment survives the failure. Neither RET can be quoted or used
  // to infer a return value or stack cleanup.
  auto Image = stackFixture({0xb8, 7, 0, 0, 0, 0x5d, 0xc3, 0x5d, 0xc3});
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_322"}, {Text + 7, "nd_fixture_323"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("eax = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("stack pointer at the return"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return 7"), std::string::npos);
  EXPECT_EQ(Page.Text.find("__asm__"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 5);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("X 401000"), std::string::npos) << Walk;
}

TEST(FastX86Windows, KeepsARegisterComputationAcrossAnUnplacedMachineReturn) {
  // MOV ESP,[ECX] / MOV EAX,7 / RET 8. The register write survives.
  // Neither the destination nor the cleanup is a fact about a C return.
  // The other entry only replaces ESP and has no independent result.
  auto Image = stackFixture(
      {0x8b, 0x21, 0xb8, 7, 0, 0, 0, 0xc2, 8, 0, 0x8b, 0x21, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_101"}, {Text + 10, "nd_fixture_102"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Partial listing."), std::string::npos);
  EXPECT_NE(Page.Text.find("eax = 7;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("Stack pointer at RET"), std::string::npos);
  EXPECT_EQ(Page.Text.find("return 7;"), std::string::npos);
  EXPECT_NE(Page.Text.find("__asm__(\"ret 8\")"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 3u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 7);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos);
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  EXPECT_TRUE(leftOut(fasttest::decompile(Image, Entries), "nd_fixture_101"));
}

TEST(FastX86Windows, KeepsAnIndirectTableCallBeforeAStackReplacement) {
  // MOV EDX,[ECX] / CALL [EDX+4] / MOV ESP,[ESI] / RET.
  const auto Image =
      stackFixture({0x8b, 0x11, 0xff, 0x52, 4, 0x8b, 0x26, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_366"}};
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("ecx"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("Stack pointer at RET"), std::string::npos);
  EXPECT_EQ(Page.Text.find("\n    return"), std::string::npos);
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 7);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("stack pointer at the return"), std::string::npos);
}

TEST(FastX86Windows, RetainsAStoreBeforeAReturnThroughALoadedStack) {
  // MOV ESP,[ECX] / MOV [EDX],7 / RET 8. The return address and
  // cleanup remain unproved. The second entry only replaces ESP.
  const auto Image = stackFixture(
      {0x8b, 0x21, 0xc7, 2, 7, 0, 0, 0, 0xc2, 8, 0, 0x8b, 0x21, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_81"}, {Text + 11, "nd_fixture_82"}});
  const auto Body = functionText(Out, "nd_fixture_81");
  EXPECT_NE(Body.find(" = 7;"), std::string::npos) << Out;
  EXPECT_NE(Body.find("__asm__(\"ret 8\")"), std::string::npos) << Out;
  EXPECT_NE(Body.find("Stack pointer at RET"), std::string::npos) << Out;
  EXPECT_EQ(Body.find("\n    return"), std::string::npos) << Out;
  EXPECT_TRUE(leftOut(Out, "nd_fixture_82")) << Out;
}

TEST(FastX86Windows, DistinguishesOverwritingTheReturnSlotFromSavingARegister) {
  // Advancing ESP by one word makes the push overwrite the incoming
  // return slot. A plain push before the same blocked call only saves ECX.
  // LEAVE discards the stack position after the call on both paths.
  const auto Image = stackFixture({0x8d, 0x64, 0x24, 4,    0x51, 0xe8, 10, 0,
                                   0,    0,    0xc9, 0xc3, 0x51, 0xe8, 2,  0,
                                   0,    0,    0xc9, 0xc3, 0x52, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image,
                                   {{Text, "nd_fixture_83"},
                                    {Text + 12, "nd_fixture_84"},
                                    {Text + 20, "nd_fixture_85"}},
                                   View)));
  ASSERT_EQ(View.Functions.size(), 3u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find(" = ecx;"), std::string::npos) << Page.Text;
  EXPECT_NE(Page.Text.find("takes off the stack is not known"),
            std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("nd_fixture_85("), std::string::npos) << Page.Text;
  ASSERT_EQ(Page.Instructions.size(), 2u);
  EXPECT_EQ(Page.Instructions.back().first, Text + 4);
  EXPECT_FALSE(View.Functions[1].LeftOut.empty());
  EXPECT_FALSE(View.Functions[2].LeftOut.empty());
}

TEST(FastX86Windows, CallerBalanceCannotProveADisplacedCalleeReturns) {
  // An immediate RET in the caller requires a particular ESP at the
  // continuation. The callee returns through a different word.
  const auto Image = stackFixture(
      {0x8d, 0x64, 0x24, 4, 0x51, 0xe8, 1, 0, 0, 0, 0xc3, 0x52, 0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_88"}, {Text + 11, "nd_fixture_89"}});
  const auto Caller = functionText(Out, "nd_fixture_88");
  EXPECT_NE(Caller.find("Partial listing."), std::string::npos) << Out;
  EXPECT_NE(Caller.find("Callee return unverified."), std::string::npos) << Out;
  EXPECT_NE(Caller.find("Continuation assumes"), std::string::npos) << Out;
  EXPECT_TRUE(leftOut(Out, "nd_fixture_89")) << Out;
}

TEST(FastX86Windows,
     ShowsAnOpaqueFloatingReadAfterACallWithoutPassingStaleValues) {
  // FLD1 / CALL ECX / FADD ST0,ST0 / RET. There is no proof of what
  // the call leaves on the floating stack. The addition still has bytes.
  const auto Image = stackFixture(
      {0xd9, 0xe8, 0xff, 0xd1, 0xd8, 0xc0, 0xc3, 0xd9, 0xe8, 0xff, 0xd1, 0xc3});
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, {{Text, "nd_fixture_86"}, {Text + 7, "nd_fixture_87"}}, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  const auto &Page = View.Functions.front();
  ASSERT_TRUE(Page.LeftOut.empty()) << Page.LeftOut;
  EXPECT_NE(Page.Text.find("Floating stack not modeled"), std::string::npos)
      << Page.Text;
  EXPECT_NE(Page.Text.find("__asm__(\".byte 0xD8, 0xC0\")"), std::string::npos)
      << Page.Text;
  EXPECT_EQ(Page.Text.find("st0"), std::string::npos) << Page.Text;
  ASSERT_EQ(Page.Instructions.size(), 4u);
  EXPECT_FALSE(View.Functions.back().LeftOut.empty());
}

TEST(FastX86Windows, PartialOrOverwrittenRegistersCannotJustifyACut) {
  // MOV AL,7 and MOV EAX,7 / MOV EAX,ECX leave no known whole
  // register at the call. Both cleanups would have to be negative.
  const auto Image =
      stackFixture({0xb0, 7, 0xff, 0xd1, 0x83, 0xc4, 2,    0xc3, 0xb8, 7,   0,
                    0,    0, 0x89, 0xc8, 0xff, 0xd1, 0x83, 0xc4, 2,    0xc3});
  const auto Out = fasttest::decompile(
      Image, {{Text, "nd_fixture_74"}, {Text + 8, "nd_fixture_75"}});
  EXPECT_TRUE(leftOut(Out, "nd_fixture_74")) << Out;
  EXPECT_TRUE(leftOut(Out, "nd_fixture_75")) << Out;
}

TEST(FastX86Windows, StopsBeforeAContradictionWithAPreparedRegister) {
  // MOV EDX,7 / CALL ECX / ADD ESP,2 / RET. The assignment is
  // independent of the impossible cleanup. No C call may be inferred.
  const auto Image =
      stackFixture({0xba, 7, 0, 0, 0, 0xff, 0xd1, 0x83, 0xc4, 2, 0xc3});
  const auto Out = fasttest::decompile(Image, {{Text, "nd_fixture_73"}});
  EXPECT_FALSE(leftOut(Out, "nd_fixture_73")) << Out;
  EXPECT_NE(Out.find("edx = 7;"), std::string::npos) << Out;
  EXPECT_NE(Out.find("take off the stack does not"), std::string::npos) << Out;
  EXPECT_NE(Out.find("Partial listings: 1"), std::string::npos) << Out;
}

TEST(FastX86Windows, RendersALargeListingOnceWithAllInstructionStarts) {
  std::vector<uint8_t> Code(fast::limits::kLargeListingInstructions, 0x90);
  Code.insert(Code.end(), {0x85, 0xc9, 0x74, 2, 0x50, 0xc3, 0xc3});
  const auto Image = stackFixture(Code);
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(Image, {{Text, "nd_fixture_37"}}, View)));
  ASSERT_EQ(View.Functions.size(), 1u);
  const auto &F = View.Functions.front();
  ASSERT_TRUE(F.LeftOut.empty()) << F.LeftOut;
  EXPECT_NE(F.Text.find("__asm__(\"ret\");"), std::string::npos) << F.Text;
  ASSERT_EQ(F.Instructions.size(), fast::limits::kLargeListingInstructions + 5);
  EXPECT_EQ(F.Instructions.front().first, Text);
  EXPECT_EQ(F.Instructions.back().first, Text + Code.size() - 1);
}

TEST(FastX86Windows, FollowsOnlyImmutableCasesInAFixedImage) {
  // CMP EAX,1 / JA default / JMP [EAX*4 + table]. The table is in code.
  auto Image =
      stackFixture({0x83, 0xf8, 1,    0x77, 19,   0xff, 0x24, 0x85, 0x20, 0x10,
                    0x40, 0,    0xb8, 11,   0,    0,    0,    0xc3, 0xb8, 22,
                    0,    0,    0,    0xc3, 0xb8, 33,   0,    0,    0,    0xc3,
                    0xcc, 0xcc, 0x0c, 0x10, 0x40, 0,    0x12, 0x10, 0x40, 0});
  const auto Read = [&] {
    return fasttest::decompile(Image, {{Text, "nd_fixture_22"}});
  };
  EXPECT_TRUE(leftOut(Read(), "nd_fixture_22"));
  Image.LoadsAtLinkAddress = true;
  const auto Fixed = Read();
  EXPECT_FALSE(leftOut(Fixed, "nd_fixture_22")) << Fixed;
  EXPECT_NE(Fixed.find("case 0:"), std::string::npos) << Fixed;
  EXPECT_NE(Fixed.find("case 1:"), std::string::npos) << Fixed;
  // Case zero is a separately listed entry. Keep case one's original
  // index, with the machine target as the default arm.
  const std::vector<std::pair<va_t, std::string>> Split{
      {Text, "nd_fixture_38"}, {Text + 12, "nd_fixture_39"}};
  const auto Mixed = fasttest::decompile(Image, Split);
  const auto Branch = functionText(Mixed, "nd_fixture_38");
  EXPECT_NE(Branch.find("destination at another function entry"),
            std::string::npos)
      << Mixed;
  EXPECT_NE(Branch.find("case 1:"), std::string::npos) << Mixed;
  EXPECT_EQ(Branch.find("case 0:"), std::string::npos) << Mixed;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Split, OS)));
  EXPECT_NE(Walk.find("another function starts"), std::string::npos) << Walk;
  Image.BaseRelocations.push_back({Text + 33, 3});
  EXPECT_TRUE(leftOut(Read(), "nd_fixture_22"));
  Image.BaseRelocations.clear();
  Image.Segments.front().Data[38] = 0x50;
  EXPECT_TRUE(leftOut(Read(), "nd_fixture_22"));
  Image.Segments.front().Data[38] = 0x40;
  Image.Segments.front().Flags = Image.Sections.front().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable |
      SegmentFlags::Writable;
  EXPECT_TRUE(leftOut(Read(), "nd_fixture_22"));
}

TEST(FastX86Windows, ConsumesOneFloatingArgumentAcrossATailDispatcher) {
  // FLD1 / CALL / RET. The dispatcher transfers to two routines
  // that both pop ST0 into a local integer and return it in EAX.
  std::vector<uint8_t> Bytes{0xd9, 0xe8, 0xe8, 1,    0,    0,    0,    0xc3,
                             0x85, 0xc9, 0x74, 6,    0x50, 0xdb, 0x1c, 0x24,
                             0x58, 0xc3, 0x50, 0xdb, 0x1c, 0x24, 0x58, 0xc3};
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_23"},
      {Text + 8, "nd_fixture_24"},
      {Text + 12, "nd_fixture_25"},
      {Text + 18, "nd_fixture_26"}};
  const auto Read = [&] {
    return fasttest::decompile(stackFixture(Bytes), Entries);
  };
  fast::FastDecompileOutput View;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunctions(stackFixture(Bytes), Entries, View)));
  ASSERT_EQ(View.Functions.size(), Entries.size());
  unsigned Anchored = 0;
  for (const auto &Mark : View.Functions[1].Lines)
    Anchored += Mark.second == Text + 10;
  EXPECT_EQ(Anchored, 2u);
  const std::string Full = Read();
  EXPECT_FALSE(leftOut(Full, "nd_fixture_23")) << Full;
  EXPECT_NE(Full.find("0 left out"), std::string::npos) << Full;
  const auto Dispatch = functionText(Full, "nd_fixture_24");
  EXPECT_NE(Dispatch.find("long double st0"), std::string::npos) << Dispatch;
  EXPECT_LT(Dispatch.find("if ("), Dispatch.find("goto nd_fixture_25"))
      << Dispatch;
  EXPECT_NE(Dispatch.find("goto nd_fixture_26"), std::string::npos) << Dispatch;
  EXPECT_NE(Full.find("1.0L)"), std::string::npos) << Full;
  Bytes[3] = 5; // Direct call to the first conversion.
  const auto Direct = Read();
  EXPECT_NE(Direct.find("nd_fixture_25(1.0L)"), std::string::npos) << Direct;
  Bytes[3] = 1;
  Bytes[18] = 0xc3; // The other arm consumes nothing.
  const auto Mixed = Read();
  EXPECT_TRUE(leftOut(Mixed, "nd_fixture_23")) << Mixed;
  Bytes[3] = 5;
  Bytes[13] = 0xd9;
  Bytes[14] = 0xc9; // FXCH ST(1) needs a second value.
  const auto Deep = Read();
  EXPECT_TRUE(leftOut(Deep, "nd_fixture_23")) << Deep;
}

TEST(FastX86Windows, KeepsTheFloatingStackOnTheLocalArmOfAConditionalExit) {
  // FLD1 / TEST ECX,ECX / JZ other. Both paths consume one value,
  // but only the taken path leaves the function at the branch.
  const auto Image =
      stackFixture({0xd9, 0xe8, 0x85, 0xc9, 0x74, 6, 0x50, 0xdb, 0x1c, 0x24,
                    0x58, 0xc3, 0x50, 0xdb, 0x1c, 0x24, 0x58, 0xc3});
  const auto Output = fasttest::decompile(
      Image, {{Text, "nd_fixture_31"}, {Text + 12, "nd_fixture_32"}});
  EXPECT_NE(Output.find("0 left out"), std::string::npos) << Output;
  EXPECT_EQ(Output.find("x87 argument unavailable"), std::string::npos)
      << Output;
}

TEST(FastX86Windows, ListsAnOrdinaryCallAfterPoppingTheIncomingValue) {
  // PUSH EAX / FISTP [ESP] / POP EAX consumes the incoming ST0 before CALL.
  const auto Image = stackFixture({0x50, 0xdb, 0x1c, 0x24, 0x58, 0xe8, 1, 0, 0,
                                   0, 0xc3, 0xb8, 7, 0, 0, 0, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_44"}, {Text + 11, "nd_fixture_45"}};
  const auto Output = fasttest::decompile(Image, Entries);
  EXPECT_NE(Output.find("0 left out"), std::string::npos) << Output;
  const auto From = functionText(Output, "nd_fixture_44");
  EXPECT_NE(From.find("long double st0"), std::string::npos) << Output;
  EXPECT_NE(From.find("nd_fixture_45()"), std::string::npos) << Output;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87 input crosses an unproved call"), std::string::npos)
      << Walk;
}

TEST(FastX86Windows, NeverForwardsAnAlreadyConsumedFloatingArgument) {
  // FLD1 / FSTP ST0 / JMP consumer. The initial value was popped.
  const auto Image = stackFixture(
      {0xd9, 0xe8, 0xdd, 0xd8, 0xeb, 0, 0x50, 0xdb, 0x1c, 0x24, 0x58, 0xc3});
  const auto Output = fasttest::decompile(
      Image, {{Text, "nd_fixture_40"}, {Text + 6, "nd_fixture_41"}});
  EXPECT_NE(Output.find("Partial listings: 1"), std::string::npos) << Output;
  EXPECT_NE(Output.find("x87 argument unavailable"), std::string::npos)
      << Output;
  EXPECT_EQ(Output.find("nd_fixture_41(1.0L)"), std::string::npos) << Output;
}

TEST(FastX86Windows, MarksOnlyTheConditionalExitMissingItsFloatingArgument) {
  // An external arm needs ST0. The local arm just returns an integer.
  // Neither the test nor the branch supplies the missing value.
  const auto Check = [&](const std::vector<uint8_t> &Bytes, unsigned Offset,
                         const char *Exit) {
    const auto Image = stackFixture(Bytes);
    const std::vector<std::pair<va_t, std::string>> Entries{
        {Text, "nd_fixture_33"}, {Text + Offset, "nd_fixture_34"}};
    const auto Output = fasttest::decompile(Image, Entries);
    EXPECT_NE(Output.find("0 left out"), std::string::npos) << Output;
    EXPECT_NE(Output.find("Partial listings: 1"), std::string::npos) << Output;
    const auto From = functionText(Output, "nd_fixture_33");
    EXPECT_NE(From.find(Exit), std::string::npos) << Output;
    EXPECT_EQ(From.find("long double st0"), std::string::npos) << Output;
    std::string Walk;
    llvm::raw_string_ostream OS(Walk);
    ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
    EXPECT_NE(Walk.find("x87 stack holds 0 values at the call"),
              std::string::npos)
        << Walk;
  };
  Check({0x85, 0xc9, 0x74, 6, 0xb8, 7, 0, 0, 0, 0xc3, 0x50, 0xdb, 0x1c, 0x24,
         0x58, 0xc3},
        10,
        "return nd_fixture_34(__unknown_st0() "
        "/* x87 argument unavailable */); // jumps there");
  Check({0x85, 0xc9, 0x74, 6, 0x50, 0xdb, 0x1c, 0x24, 0x58, 0xc3, 0xb8, 7, 0, 0,
         0, 0xc3},
        4,
        "if (ecx != 0) goto nd_fixture_34; "
        "// x87 argument unavailable on fallthrough");
}

TEST(FastX86Windows, TracksDuplicatedTopAndReportsAMissingInputOnlyInListings) {
  // Both stores read the same incoming value. FLD ST(0) puts its copy in
  // another physical slot. Popping both leaves an empty register stack.
  std::vector<uint8_t> Bytes{0xd9, 0xe8, 0xe8, 1,    0,    0,    0,
                             0xc3, 0x50, 0xd9, 0xc0, 0xd9, 0x1c, 0x24,
                             0xdb, 0x1c, 0x24, 0x58, 0xc3};
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_27"}, {Text + 8, "nd_fixture_28"}};
  const auto Full = fasttest::decompile(stackFixture(Bytes), Entries);
  EXPECT_NE(Full.find("nd_fixture_28(1.0L)"), std::string::npos) << Full;
  EXPECT_NE(Full.find("0 left out"), std::string::npos) << Full;
  Bytes[0] = 0xdb;
  Bytes[1] = 0xe3; // FNINIT empties the register stack.
  const auto Image = stackFixture(Bytes);
  const auto Partial = fasttest::decompile(Image, Entries);
  EXPECT_NE(Partial.find("Partial listings: 1"), std::string::npos) << Partial;
  EXPECT_NE(
      Partial.find(
          "nd_fixture_28(__unknown_st0() /* x87 argument unavailable */)"),
      std::string::npos)
      << Partial;
  EXPECT_EQ(Partial.find("nd_fixture_27(long double"), std::string::npos)
      << Partial;
  // The missing argument belongs to the caller. Its callee still has
  // a complete listing, even when both appear on the same output stream.
  fast::FastDecompileOutput View;
  ASSERT_FALSE(
      static_cast<bool>(fast::fastDecompileFunctions(Image, Entries, View)));
  ASSERT_EQ(View.Functions.size(), 2u);
  EXPECT_TRUE(View.Functions.front().Partial);
  EXPECT_FALSE(View.Functions.back().Partial);
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("x87 stack holds 0 values at the call"),
            std::string::npos)
      << Walk;
}

TEST(FastX86Windows, SeparatesVectorArgumentsFromTheFloatingStackTop) {
  // The same consumer stores XMM0 through ECX and converts ST0 to EAX.
  // Passing ST0 does not imply values in any higher vector registers.
  const auto Image =
      stackFixture({0xd9, 0xe8, 0xe8, 1, 0, 0, 0, 0xc3, 0xf2, 0x0f, 0x11, 1,
                    0x50, 0xdb, 0x1c, 0x24, 0x58, 0xc3});
  const auto Output = fasttest::decompile(
      Image, {{Text, "nd_fixture_29"}, {Text + 8, "nd_fixture_30"}});
  const auto Consumer = functionText(Output, "nd_fixture_30");
  EXPECT_NE(Output.find("0 left out"), std::string::npos) << Output;
  EXPECT_NE(Consumer.find("uint64_t xmm0_0, long double st0)"),
            std::string::npos)
      << Output;
  EXPECT_EQ(Consumer.find("xmm1"), std::string::npos) << Output;
  EXPECT_NE(Output.find("nd_fixture_30(/* ecx */ ecx, xmm0_0, 1.0L)"),
            std::string::npos)
      << Output;
}

TEST(FastX86Windows, RequiresAFullStackResetOnEveryContinuation) {
  // Each call goes through EAX. The first two functions restore ESP
  // before reading it on either path. The others read a stack word, use
  // the low half, write only that half, or pass the stack to another call.
  const auto Read = [](std::initializer_list<uint8_t> Tail) {
    std::vector<uint8_t> Bytes{0x55, 0x89, 0xe5, 0x6a, 7, 0xff, 0xd0};
    Bytes.insert(Bytes.end(), Tail.begin(), Tail.end());
    return fasttest::decompile(stackFixture(Bytes), {{Text, "nd_fixture_07"}});
  };
  const auto Check = [&](const std::string &Output) {
    const auto Body = functionText(Output, "nd_fixture_07");
    EXPECT_NE(Body.find("replaced before use"), std::string::npos) << Output;
    EXPECT_EQ(Output.find("Partial listings"), std::string::npos) << Output;
    EXPECT_NE(Body.find("return "), std::string::npos) << Output;
  };
  // TEST EAX,EAX / JZ / MOV ESP,EBP / POP EBP / RET / LEAVE / RET.
  Check(Read({0x85, 0xc0, 0x74, 4, 0x89, 0xec, 0x5d, 0xc3, 0xc9, 0xc3}));
  // LEA ESP,[EBP-4] / ADD ESP,4 / POP EBP / RET.
  Check(Read({0x8d, 0x65, 0xfc, 0x83, 0xc4, 4, 0x5d, 0xc3}));
  for (const auto &Output :
       {Read({0x85, 0xc0, 0x74, 3, 0x8b, 4, 0x24, 0xc9, 0xc3}),
        Read({0x66, 0x89, 0xe0, 0xc9, 0xc3}),
        Read({0x66, 0x89, 0xec, 0xc9, 0xc3}), Read({0xff, 0xd0, 0xc9, 0xc3})}) {
    EXPECT_NE(Output.find("Partial listings: 1"), std::string::npos) << Output;
    EXPECT_NE(Output.find("stack pointer kept symbolic"), std::string::npos)
        << Output;
  }
}

TEST(FastX86Windows, KeepsDistinctPostCallAddressesOutOfFrameSlots) {
  // Two calls followed by stores at different offsets, then LEAVE.
  const auto Image = stackFixture({0x55, 0x89, 0xe5, 0xff, 0xd0, 0xc7, 0x44,
                                   0x24, 4,    7,    0,    0,    0,    0xff,
                                   0xd1, 0x89, 0x44, 0x24, 0xfc, 0xc9, 0xc3});
  const std::vector<std::pair<va_t, std::string>> Entries{
      {Text, "nd_fixture_08"}};
  const auto Output = fasttest::decompile(Image, Entries);
  EXPECT_NE(Output.find("Partial listings: 1"), std::string::npos) << Output;
  EXPECT_NE(Output.find("__stack_after_call(0x401003) + 4"), std::string::npos)
      << Output;
  EXPECT_NE(Output.find("__stack_after_call(0x40100d) - 4"), std::string::npos)
      << Output;
  std::string Walk;
  llvm::raw_string_ostream OS(Walk);
  ASSERT_FALSE(static_cast<bool>(fast::fastWalk(Image, Entries, OS)));
  EXPECT_NE(Walk.find("takes off the stack is not known"), std::string::npos)
      << Walk;
}

TEST(FastX86Windows, NeverBalancesAReturnAgainstAnAlignedStackOrigin) {
  // Establish a frame, align ESP, call through EAX and read a stack word.
  std::vector<uint8_t> Bytes{0x55, 0x89, 0xe5, 0x83, 0xe4, 0xf0,
                             0xff, 0xd0, 0x8b, 4,    0x24, 0xc3};
  const auto Read = [&] {
    return fasttest::decompile(stackFixture(Bytes), {{Text, "nd_fixture_10"}});
  };
  const auto Open = Read();
  EXPECT_TRUE(leftOut(Open, "nd_fixture_10")) << Open;
  Bytes.insert(Bytes.end() - 1, 0xc9); // LEAVE restores the frame before RET.
  const auto Restored = Read();
  EXPECT_NE(Restored.find("__stack_after_call(0x401006)"), std::string::npos)
      << Restored;
  EXPECT_NE(Restored.find("Partial listings: 1"), std::string::npos)
      << Restored;
}

TEST(FastX86Windows, KeepsTheRuntimeTargetWhenCleanupIsUnknown) {
  // The call can consume the pushed argument. A jump through its result
  // gives no proof that the stack has been restored.
  const auto Image = stackFixture({0x6a, 7, 0xff, 0xd0, 0xff, 0xe0});
  const auto Output = fasttest::decompile(Image, {{Text, "nd_fixture_11"}});
  EXPECT_NE(Output.find("stack pointer kept symbolic"), std::string::npos)
      << Output;
  EXPECT_NE(Output.find("goto *"), std::string::npos) << Output;
  EXPECT_NE(Output.find("runtime target"), std::string::npos) << Output;
}

TEST(FastX86Windows, CouplesReturnConstraintsWithoutSplittingAnUnknownSum) {
  // SUB ESP,amount / CALL EAX / MOV ESI,ESP / CALL EDX / MOV EAX,ESI / RET.
  const auto Read = [](uint32_t Amount) {
    const auto Image = stackFixture(
        {0x81, 0xec, static_cast<uint8_t>(Amount),
         static_cast<uint8_t>(Amount >> 8), static_cast<uint8_t>(Amount >> 16),
         static_cast<uint8_t>(Amount >> 24), 0xff, 0xd0, 0x89, 0xe6, 0xff, 0xd2,
         0x89, 0xf0, 0xc3});
    return fasttest::decompile(Image, {{Text, "nd_fixture_09"}});
  };
  // A callee can remove at most the largest whole-word RET immediate.
  constexpr uint32_t Both = 2 * 65532;
  const auto Fixed = Read(Both);
  EXPECT_FALSE(leftOut(Fixed, "nd_fixture_09")) << Fixed;
  EXPECT_EQ(Fixed.find("stack cleanup unknown"), std::string::npos) << Fixed;
  const auto Open = Read(8);
  EXPECT_NE(Open.find("__stack_after_call(0x401006)"), std::string::npos)
      << Open;
  EXPECT_NE(Open.find("Partial listings: 1"), std::string::npos) << Open;
  for (const auto &Output : {Read(Both + 4), Read(6)}) {
    EXPECT_TRUE(leftOut(Output, "nd_fixture_09")) << Output;
    EXPECT_NE(Output.find("take off the stack does not"), std::string::npos)
        << Output;
  }
}

TEST(FastX86Windows, ChecksLongChainsWithoutChoosingAnArbitraryCleanup) {
  // SUB ESP,amount / 40 indirect calls / RET. The total is known.
  const auto Read = [](uint32_t Amount) {
    std::vector<uint8_t> Bytes{0x81,
                               0xec,
                               static_cast<uint8_t>(Amount),
                               static_cast<uint8_t>(Amount >> 8),
                               static_cast<uint8_t>(Amount >> 16),
                               static_cast<uint8_t>(Amount >> 24)};
    for (unsigned I = 0; I < 40; ++I)
      Bytes.insert(Bytes.end(), {0xff, 0xd0});
    Bytes.push_back(0xc3);
    return fasttest::decompile(stackFixture(Bytes), {{Text, "nd_fixture_16"}});
  };
  const auto Open = Read(4);
  EXPECT_NE(Open.find("Partial listings: 1"), std::string::npos) << Open;
  EXPECT_NE(Open.find("stack pointer kept symbolic"), std::string::npos)
      << Open;
  constexpr uint32_t All = 40 * 65532;
  const auto Fixed = Read(All);
  EXPECT_FALSE(leftOut(Fixed, "nd_fixture_16")) << Fixed;
  EXPECT_EQ(Fixed.find("stack cleanup unknown"), std::string::npos) << Fixed;
  const auto Excess = Read(All + 4);
  EXPECT_TRUE(leftOut(Excess, "nd_fixture_16")) << Excess;
  EXPECT_NE(Excess.find("take off the stack does not"), std::string::npos)
      << Excess;
}

TEST(FastX86Windows, SeparatesTheTwoExitsAfterAnUnplacedCall) {
  // PUSH 7 / CALL EAX / TEST EAX,EAX / JZ to the second entry.
  const auto Image =
      stackFixture({0x6a, 7, 0xff, 0xd0, 0x85, 0xc0, 0x74, 1, 0xc3, 0xc3});
  const auto Output = fasttest::decompile(Image, {{Text, "nd_fixture_17"},
                                                  {Text + 8, "nd_fixture_18"},
                                                  {Text + 9, "nd_fixture_19"}});
  const auto F = functionText(Output, "nd_fixture_17");
  const auto Test = F.find("if (");
  const auto Fall = F.find("goto nd_fixture_18;");
  const auto Taken = F.find("goto nd_fixture_19;");
  EXPECT_LT(Test, Fall) << Output;
  EXPECT_LT(Fall, Taken) << Output;
  EXPECT_NE(Taken, std::string::npos) << Output;
  EXPECT_NE(F.find("stack pointer kept symbolic"), std::string::npos) << Output;
  EXPECT_EQ(F.find("return "), std::string::npos) << Output;
}

// A routine that returns with the stack pointer moved, as one that makes
// its caller's frame does, is left out, and a call of it moves its
// caller's stack pointer by what is not known: a caller whose frame
// register restores the stack pointer is left out too, not read with the
// routine's return taken to take nothing off.
TEST(FastX86Windows, LeavesOutACallOfARoutineThatMovesTheStackPointer) {
  const std::string Text = decompile();
  EXPECT_NE(Text.find("// moves_stack at 0x4011B0 is left out: the stack "
                      "pointer at the return at 0x4011B5 is not where the "
                      "function started"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("// frame_moves_stack at 0x4011C0 is left out: what "
                      "the call at 0x4011C3 takes off the stack is not known"),
            std::string::npos)
      << Text;
}

TEST(FastX86Windows, DistinguishesAnUnplacedReturnFromAKnownDisplacement) {
  // The first callee aligns ESP, losing its entry-relative position.
  // The second returns one word below its entry. Both callers use LEAVE.
  const auto Image =
      stackFixture({0x83, 0xe4, 0xf0, 0xc3, 0x55, 0x89, 0xe5, 0xe8, 0xf4,
                    0xff, 0xff, 0xff, 0xc9, 0xc3, 0x50, 0xc3, 0x55, 0x89,
                    0xe5, 0xe8, 0xf6, 0xff, 0xff, 0xff, 0xc9, 0xc3});
  const auto Output =
      fasttest::decompile(Image, {{Text, "nd_fixture_12"},
                                  {Text + 4, "nd_fixture_13"},
                                  {Text + 14, "nd_fixture_14"},
                                  {Text + 16, "nd_fixture_15"}});
  EXPECT_TRUE(leftOut(Output, "nd_fixture_12")) << Output;
  EXPECT_NE(
      functionText(Output, "nd_fixture_13").find("stack pointer kept symbolic"),
      std::string::npos)
      << Output;
  EXPECT_TRUE(leftOut(Output, "nd_fixture_14")) << Output;
  EXPECT_TRUE(leftOut(Output, "nd_fixture_15")) << Output;
}

TEST(FastX86Windows, FailedRecursiveRetryKeepsTheMovingReturnUnknown) {
  // A recursive call followed by ADD ESP,4 cannot reach RET 8 with the
  // original stack pointer. With an unknown cleanup the equation fails
  // before the evaluator reaches the same return check. Neither reading
  // proves that callers can use the immediate on RET.
  constexpr uint8_t Bytes[] = {0xe8, 0xfb, 0xff, 0xff, 0xff, 0x83, 0xc4,
                               4,    0xc2, 8,    0,    0x55, 0x89, 0xe5,
                               0xe8, 0xed, 0xff, 0xff, 0xff, 0xc9, 0xc3,
                               0xb8, 42,   0,    0,    0,    0xc3};
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = Text;
  fasttest::mapBytes(Image, ".text", Text,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  const auto Output =
      fasttest::decompile(Image, {{Text, "nd_fixture_01"},
                                  {Text + 11, "nd_fixture_02"},
                                  {Text + 21, "nd_fixture_03"}});
  EXPECT_TRUE(leftOut(Output, "nd_fixture_01")) << Output;
  EXPECT_TRUE(leftOut(Output, "nd_fixture_02")) << Output;
  EXPECT_NE(Output.find("takes off the stack is not known"), std::string::npos)
      << Output;
  EXPECT_FALSE(functionText(Output, "nd_fixture_03").empty()) << Output;
}

// A jump to another function's entry gives the frame back only where the
// entry starts a function: one within a function, as a walk may take its
// epilogue for, is jumped or run into with the frame in place. Neither
// says where the stack pointer is.
TEST(FastX86Windows, TakesNoPlaceOfTheStackPointerFromLeavingForAnEntry) {
  const std::string Text = decompile();
  for (const char *Name : {"mystery_then_jump", "runs_into"}) {
    const auto Body = functionText(Text, Name);
    EXPECT_NE(Body.find("stack pointer kept symbolic"), std::string::npos)
        << Text;
    EXPECT_NE(Body.find("goto "), std::string::npos) << Body;
    EXPECT_NE(Body.find("transfer not followed"), std::string::npos) << Body;
    EXPECT_EQ(Body.find("return "), std::string::npos) << Body;
  }
}

// A function that leaves by a jump through an import's slot takes off
// what the import does, and so does the loader's stub of an import: what
// is known of Sleep, and what the caller's return needs of nd_mystery.
TEST(FastX86Windows, FollowsWhatAJumpThroughAnImportsSlotTakesOff) {
  const std::string Text = decompile();
  EXPECT_NE(functionText(Text, "calls_thunk_sleep").find("return Sleep(7);"),
            std::string::npos)
      << Text;
  EXPECT_NE(
      functionText(Text, "calls_thunk_mystery").find("return nd_mystery(7);"),
      std::string::npos)
      << Text;
  EXPECT_NE(functionText(Text, "calls_stub_sleep").find("return Sleep(8);"),
            std::string::npos)
      << Text;
  EXPECT_NE(
      functionText(Text, "calls_stub_mystery").find("return nd_mystery(9);"),
      std::string::npos)
      << Text;
}

// A function of 32-bit structured exception handling, at 0x401000, whose
// __finally body the function calls itself on its way out, as MSVC writes
// it, and which the scope table names too, beside a filter of another scope
// whose __except body lies past the function:
//
//   f_finally: push ebp; mov ebp, esp; push 1; call g; add esp, 4;
//              call fin; mov esp, ebp; pop ebp; ret
//   fin:       mov eax, 7; ret
//   flt:       mov eax, 1; ret
//   g:         ret
constexpr uint8_t FinallyCode[] = {
    0x55, 0x89, 0xe5, 0x6a, 0x01, 0xe8, 0x18, 0x00, 0x00, 0x00, 0x83, 0xc4,
    0x04, 0xe8, 0x04, 0x00, 0x00, 0x00, 0x89, 0xec, 0x5d, 0xc3, 0xb8, 0x07,
    0x00, 0x00, 0x00, 0xc3, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0xc3,
};
constexpr va_t FinallyFunction = 0x401000, FinallyBody = 0x401016,
               FinallyFilter = 0x40101c, FinallyCallee = 0x401022;

std::string decompileFinally() {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = FinallyFunction;
  fasttest::mapBytes(Image, ".text", FinallyFunction,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(FinallyCode), std::end(FinallyCode));
  ExceptionFunction Unwind;
  Unwind.CodeRange = {FinallyFunction, FinallyCallee};
  RegistrationChainInfo Chain;
  RegistrationScopeRecord Scope;
  Scope.EnclosingLevel = -2;
  Scope.HandlerVA = FinallyBody;
  Scope.IsFinally = true;
  Chain.Scopes.push_back(Scope);
  RegistrationScopeRecord Filtered;
  Filtered.EnclosingLevel = -2;
  Filtered.FilterVA = FinallyFilter;
  Filtered.HandlerVA = FinallyCallee;
  Chain.Scopes.push_back(Filtered);
  Unwind.Registration = Chain;
  Image.ExceptionMetadata.Functions.push_back(Unwind);
  Image.ExceptionMetadata.rebuildIndex();
  return fasttest::decompile(Image, {{FinallyFunction, "f_finally"},
                                     {FinallyBody, "fin"},
                                     {FinallyCallee, "g"}});
}

// A __finally body, and a filter, are routines the runtime calls, and the
// function itself for a __finally, that return to their caller: no path of
// the function's own goes through them, though they lie among its code.
TEST(FastX86Windows, ReadsA32BitFinallyBodyAsARoutineOfItsOwn) {
  const std::string Text = decompileFinally();
  EXPECT_FALSE(leftOut(Text, "f_finally")) << Text;
  const std::string Function = functionText(Text, "f_finally");
  EXPECT_NE(Function.find("return fin();"), std::string::npos) << Function;
  EXPECT_NE(functionText(Text, "fin").find("return 7;"), std::string::npos)
      << Text;
}

// A function of 32-bit structured exception handling, at 0x401000, as MSVC
// lays out _except_handler4's frame, whose filter sends unwinding to an
// __except body that puts back the stack pointer the function saved and
// goes on to its way out; and a function that releases the word it pushed
// for a call of an import nothing is known of right after the call:
//
//   f_except:   push ebp; mov ebp, esp; push -2; push 0x402000;
//               push 0x401100; mov eax, fs:[0]; push eax; sub esp, 8;
//               push ebx; push esi; push edi; lea eax, [ebp-0x10];
//               mov fs:[0], eax; mov [ebp-0x18], esp; mov [ebp-4], 0;
//               push [ebp+8]; call g; add esp, 4; mov [ebp-4], -2;
//               mov eax, 1;
//         done: mov ecx, [ebp-0x10]; mov fs:[0], ecx; pop edi; pop esi;
//               pop ebx; mov esp, ebp; pop ebp; ret
//   flt:        mov eax, 1; ret
//   exc:        mov esp, [ebp-0x18]; mov [ebp-4], -2; push 1;
//               call [nd_unknown]; add esp, 4; mov eax, 2; jmp done
//   g:          ret
//   f_released: push ebp; mov ebp, esp; push 1; call [nd_unknown]; add esp, 4;
//               leave; ret
constexpr uint8_t ExceptCode[] = {
    0x55, 0x89, 0xe5, 0x6a, 0xfe, 0x68, 0x00, 0x20, 0x40, 0x00, 0x68, 0x00,
    0x11, 0x40, 0x00, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x50, 0x83, 0xec,
    0x08, 0x53, 0x56, 0x57, 0x8d, 0x45, 0xf0, 0x64, 0xa3, 0x00, 0x00, 0x00,
    0x00, 0x89, 0x65, 0xe8, 0xc7, 0x45, 0xfc, 0x00, 0x00, 0x00, 0x00, 0xff,
    0x75, 0x08, 0xe8, 0x42, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x04, 0xc7, 0x45,
    0xfc, 0xfe, 0xff, 0xff, 0xff, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x8b, 0x4d,
    0xf0, 0x64, 0x89, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x5f, 0x5e, 0x5b, 0x89,
    0xec, 0x5d, 0xc3, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x8b, 0x65, 0xe8,
    0xc7, 0x45, 0xfc, 0xfe, 0xff, 0xff, 0xff, 0x6a, 0x01, 0xff, 0x15, 0x00,
    0x30, 0x40, 0x00, 0x83, 0xc4, 0x04, 0xb8, 0x02, 0x00, 0x00, 0x00, 0xeb,
    0xcd, 0xc3, 0x55, 0x89, 0xe5, 0x6a, 0x01, 0xff, 0x15, 0x00, 0x30, 0x40,
    0x00, 0x83, 0xc4, 0x04, 0xc9, 0xc3,
};
constexpr va_t ExceptFunction = 0x401000, ExceptFilter = 0x401057,
               ExceptBody = 0x40105d, ExceptCallee = 0x401079,
               Released = 0x40107a, UnknownSlot = 0x403000;

std::string decompileExcept() {
  BinaryImage Image;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = ExceptFunction;
  fasttest::mapBytes(Image, ".text", ExceptFunction,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(ExceptCode), std::end(ExceptCode));
  constexpr uint8_t Slot[4] = {};
  fasttest::mapBytes(Image, ".idata", UnknownSlot,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     std::begin(Slot), std::end(Slot));
  fasttest::bindImport(Image, "nd_unknown", UnknownSlot);
  ExceptionFunction Unwind;
  Unwind.CodeRange = {ExceptFunction, ExceptCallee};
  RegistrationChainInfo Chain;
  RegistrationScopeRecord Scope;
  Scope.EnclosingLevel = -2;
  Scope.FilterVA = ExceptFilter;
  Scope.HandlerVA = ExceptBody;
  Chain.Scopes.push_back(Scope);
  Unwind.Registration = Chain;
  Image.ExceptionMetadata.Functions.push_back(Unwind);
  Image.ExceptionMetadata.rebuildIndex();
  return fasttest::decompile(Image, {{ExceptFunction, "f_except"},
                                     {ExceptFilter, "flt"},
                                     {ExceptCallee, "g"},
                                     {Released, "f_released"}});
}

// The runtime enters an __except body with the frame pointer 16 bytes
// above the registration record the function put in fs:[0], and the slot
// the function saved its stack pointer in, which only its first block
// writes, holds that stack pointer: the body that puts it back is read,
// after the function's own way out.
TEST(FastX86Windows, ReadsA32BitExceptBodyWithTheFrameItIsEnteredWith) {
  const std::string Text = decompileExcept();
  EXPECT_FALSE(leftOut(Text, "f_except")) << Text;
  EXPECT_NE(functionText(Text, "f_except").find("// unwinding enters here"),
            std::string::npos)
      << Text;
  // The filter, a function of its own here, lies among the function's
  // code, but the registration is not its frame.
  EXPECT_NE(functionText(Text, "flt").find("return 1;"), std::string::npos)
      << Text;
}

// A caller that releases exactly the words it pushed for a call, right
// after it, says the routine called leaves its arguments: it would release
// them twice otherwise.
TEST(FastX86Windows, ReadsACallWhoseCallerReleasesItsWordsAsLeavingThem) {
  const std::string Text = decompileExcept();
  EXPECT_FALSE(leftOut(Text, "f_released")) << Text;
  EXPECT_NE(functionText(Text, "f_released").find("nd_unknown(1)"),
            std::string::npos)
      << Text;
}

// Rust's records on MSVC tables name as its pads the funclets the runtime
// calls with the frame they clean up in RDX: none is a landing pad of an
// Itanium table, entered with an exception object and its selector.
TEST(FastX86Windows, ARustFuncletOnMSVCTablesIsNoLandingPad) {
  constexpr uint8_t Code[] = {
      0x48, 0x83, 0xec, 0x28,             // 0x401000 f: sub rsp, 40
      0xe8, 0x17, 0,    0,    0,          //   call g
      0x48, 0x83, 0xc4, 0x28,             //   add rsp, 40
      0xc3,                               //   ret
      0x48, 0x8b, 0x82, 0xf0, 0x01, 0, 0, // 0x40100e: mov rax, [rdx+0x1f0]
      0xc3,                               //   ret
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,       //
      0xcc, 0xcc, 0xcc, 0xcc, 0xcc,       // to 0x401020
      0xc3,                               // 0x401020 g: ret
  };
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x400000;
  Image.Entry = 0x401000;
  fasttest::mapBytes(Image, ".text", 0x401000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  ExceptionFunction Unwind;
  Unwind.CodeRange = {0x401000, 0x401020};
  RustFunctionEH Rust;
  Rust.UsesMSVCTables = true;
  RustLandingPad Funclet;
  Funclet.GuardedRange = Unwind.CodeRange;
  Funclet.PadVA = 0x40100e;
  Funclet.Kind = RustLandingPadKind::DropGlue;
  Rust.LandingPads.push_back(Funclet);
  Unwind.Rust = Rust;
  Image.ExceptionMetadata.Functions.push_back(Unwind);
  Image.ExceptionMetadata.rebuildIndex();
  const std::string Out =
      fasttest::decompile(Image, {{0x401000, "f"}, {0x401020, "g"}});
  const std::string Text = functionText(Out, "f");
  EXPECT_NE(Text.find("rdx + 0x1f0"), std::string::npos) << Out;
  EXPECT_EQ(Text.find("eh_selector"), std::string::npos) << Out;
}

} // namespace

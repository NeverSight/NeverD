//===- LibCUnwindTests.cpp - Calls an exception can leave -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "neverd/libc/LibCUnwind.h"
#include "neverd/loader/BinaryImage.h"

#include <gtest/gtest.h>

using namespace neverd;
using namespace neverd::libc;

// A C library routine that takes no function cannot unwind, nor can a
// routine of the C++ runtime the ABI makes noexcept or operator delete. A
// routine that raises, resumes or may throw an exception, one that unwinds
// the thread, one that takes a function and one NeverD does not know can.
TEST(LibCUnwind, ExternalRoutinesUnwindAsTheirDeclarationsSay) {
  for (const char *Name :
       {"printf", "malloc", "memcpy", "__cxa_begin_catch",
        "__cxa_allocate_exception", "_ZdlPv", "_ZdlPvm", "_ZSt9terminatev",
        "_Unwind_DeleteException", "__cxa_guard_release"})
    EXPECT_FALSE(externalRoutineMayUnwind(Name, BinaryFormat::ELF)) << Name;
  for (const char *Name :
       {"__cxa_throw", "__cxa_rethrow", "_Unwind_Resume", "__cxa_end_catch",
        "__cxa_bad_cast", "__cxa_guard_acquire", "pthread_exit", "qsort",
        "bsearch", "_pthread_cleanup_push", "_pthread_cleanup_pop",
        "_ZN7Thrower3runEv", ""})
    EXPECT_TRUE(externalRoutineMayUnwind(Name, BinaryFormat::ELF)) << Name;
  // Mach-O spells each symbol with an underscore first.
  EXPECT_FALSE(externalRoutineMayUnwind("_printf", BinaryFormat::MachO));
  EXPECT_FALSE(
      externalRoutineMayUnwind("___cxa_begin_catch", BinaryFormat::MachO));
  EXPECT_TRUE(externalRoutineMayUnwind("___cxa_throw", BinaryFormat::MachO));
}

namespace {
/// An unwind record of __gxx_personality_v0 at \p Entry, with \p Rows rows
/// in its call-site table.
ExceptionFunction gxxRecord(va_t Entry, unsigned Rows) {
  ExceptionFunction Record;
  Record.CodeRange = {Entry, Entry + 0x40};
  Record.FunctionEntry = Entry;
  Record.Personality = ExceptionPersonality::GxxPersonalityV0;
  Record.Itanium.emplace();
  for (unsigned I = 0; I < Rows; ++I) {
    ItaniumCallSite Site;
    Site.GuardedRange = {Entry + 4 * I, Entry + 4 * I + 4};
    Record.Itanium->CallSites.push_back(Site);
  }
  return Record;
}
} // namespace

// A function the image keeps no unwind record of cannot unwind, nor can one
// whose call-site table leaves out every call, as GCC builds a noexcept
// function; a function with a record of its own and no such table can, and
// a call of an import's stub is a call of the import.
TEST(LibCUnwind, ImageFunctionsUnwindByTheirRecords) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  // An image with no record at all says nothing of its functions.
  EXPECT_TRUE(imageCallMayUnwind(Image, 0x1000));

  ExceptionFunction Plain;
  Plain.CodeRange = {0x1100, 0x1140};
  Plain.FunctionEntry = 0x1100;
  Image.ExceptionMetadata.Functions.push_back(Plain);
  Image.ExceptionMetadata.Functions.push_back(gxxRecord(0x1200, 0));
  Image.ExceptionMetadata.Functions.push_back(gxxRecord(0x1300, 2));
  Image.ExceptionMetadata.rebuildIndex();
  EXPECT_TRUE(imageCallMayUnwind(Image, 0x1100));
  EXPECT_FALSE(imageCallMayUnwind(Image, 0x1200));
  EXPECT_TRUE(imageCallMayUnwind(Image, 0x1300));
  EXPECT_FALSE(imageCallMayUnwind(Image, 0x1400));

  EXPECT_TRUE(callsOutsideTableTerminate(Image.ExceptionMetadata.Functions[1]));
  EXPECT_FALSE(
      callsOutsideTableTerminate(Image.ExceptionMetadata.Functions[2]));
  EXPECT_FALSE(
      callsOutsideTableTerminate(Image.ExceptionMetadata.Functions[0]));
}

//===- SEHSourceRunTests.cpp - Table SEH as runnable C -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Programs for x64 Windows about what a fault shows of guarded code, and
/// programs whose functions under test are assembler text, as clang builds no
/// such code: a `__finally` MSVC compiles to jump out of itself, a function
/// profile-guided optimization lays out in two parts, a switch through a table
/// of image-relative addresses. Programs for x86 Windows, where a function
/// links a record of its scopes into a chain on the stack. NeverD exports each
/// whole program to HighC and to LLVM C. Built from that C alone at three
/// levels, it must print what the original prints. The lane builds with clang
/// and lld-link and runs the programs under Wine.
//===----------------------------------------------------------------------===//

#include "WindowsSourceLane.h"
#include "gtest/gtest.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace neverd::windows_source;

/// A program of the fixture directory.
struct Program {
  std::vector<std::string> Files;
  /// What it prints last.
  std::string LastLine;
  /// How clang compiles the original. Optimized, it may itself keep a value
  /// in a register that the dispatch of a fault overwrites.
  std::string Level = "-O1";
  Machine For = Machine::X64;
  /// A matching run can hide two stack words passed separately to %llx.
  bool CheckFormat = false;
};

/// The routines the programs and their exports import, by the DLL Windows and
/// Wine export them from.
constexpr ImportLibrary Imports[] = {
    {"crt.lib", "LIBRARY msvcrt.dll\nEXPORTS\nprintf\nvprintf\nputs\nexit\n"
                "abort\nmalloc\nfree\nmemcpy\nmemset\n"},
    // HighC defines the RtlUnwind thunk from the original image and
    // references its import slot. Resolve that slot first. The assembly
    // fixture calls RtlUnwind directly and needs the next library's thunk.
    {"unwind-slot.lib", "LIBRARY ntdll.dll\nEXPORTS\nRtlUnwind DATA\n"},
    {"ntdll.lib", "LIBRARY ntdll.dll\nEXPORTS\nRtlCaptureContext\n"
                  "RtlRestoreContext\nRtlUnwind\n__chkstk\n"},
    {"vcruntime.lib",
     "LIBRARY vcruntime140.dll\nEXPORTS\n__C_specific_handler\n"},
};

/// The import of `_local_unwind`, which a program that holds the routine
/// itself does without.
constexpr ImportLibrary UnwindImport[] = {
    {"unwind.lib", "LIBRARY vcruntime140.dll\nEXPORTS\n_local_unwind\n"}};

/// The same for x86, where the compiler calls routines of ntdll.dll for the
/// arithmetic of 64-bit integers.
constexpr ImportLibrary Imports32[] = {
    {"crt.lib", "LIBRARY msvcrt.dll\nEXPORTS\nprintf\nvprintf\nputs\nexit\n"
                "abort\nmalloc\nfree\nmemcpy\nmemset\n_except_handler3\n"
                "_local_unwind2\n_global_unwind2\n"},
    {"ntdll.lib", "LIBRARY ntdll.dll\nEXPORTS\n_alldiv\n_allmul\n_allrem\n"
                  "_allshl\n_allshr\n_aulldiv\n_aullrem\n_aullshr\n"
                  "_chkstk\n"},
};

/// What every object with floating-point code refers to, and the division the
/// compiler's runtime library holds: HighC divides 128 bits by 64 for DIV.
constexpr const char *Shims = R"(int _fltused = 0;
#ifdef __SIZEOF_INT128__
typedef unsigned __int128 Wide;
static Wide divide(Wide A, Wide B, Wide *Rest) {
  Wide Quotient = 0, Part = 0;
  for (int Bit = 127; Bit >= 0; --Bit) {
    Part = Part << 1 | (A >> Bit & 1);
    if (Part >= B) {
      Part -= B;
      Quotient |= (Wide)1 << Bit;
    }
  }
  *Rest = Part;
  return Quotient;
}
Wide __udivti3(Wide A, Wide B) {
  Wide Rest;
  return divide(A, B, &Rest);
}
Wide __umodti3(Wide A, Wide B) {
  Wide Rest;
  divide(A, B, &Rest);
  return Rest;
}
#endif
)";

/// The function an export calls the program's entry point.
std::optional<std::string> entryFunction(const std::string &Image) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  const auto *COFF =
      llvm::dyn_cast<llvm::object::COFFObjectFile>(Binary->getBinary());
  if (!COFF || (!COFF->getPE32PlusHeader() && !COFF->getPE32Header()))
    return std::nullopt;
  return "sub_" +
         llvm::utohexstr(COFF->getImageBase() +
                         (COFF->getPE32PlusHeader()
                              ? COFF->getPE32PlusHeader()->AddressOfEntryPoint
                              : COFF->getPE32Header()->AddressOfEntryPoint));
}

/// The same executable can observe a different exception code with the
/// native runtime. Compare to the original again with that runtime, using
/// exactly the binaries already checked with Wine's built-in handler.
void replayWithNativeRuntime(const Lane &Tools, const Scratch &Dir,
                             llvm::ArrayRef<std::string> Images,
                             llvm::StringRef LastLines) {
  const char *Runtime = std::getenv("NEVERD_TEST_WIN64_VCRUNTIME140");
  if (!Runtime)
    return;
  SCOPED_TRACE(Runtime);
  const std::string DLL = Dir.file("vcruntime140.dll");
  const auto Error = llvm::sys::fs::copy_file(Runtime, DLL);
  ASSERT_FALSE(Error) << Error.message();
  auto File = llvm::object::ObjectFile::createObjectFile(DLL);
  if (!File)
    FAIL() << llvm::toString(File.takeError());
  const auto *COFF =
      llvm::dyn_cast<llvm::object::COFFObjectFile>(File->getBinary());
  ASSERT_TRUE(COFF && COFF->getPE32PlusHeader() &&
              COFF->getMachine() == llvm::COFF::IMAGE_FILE_MACHINE_AMD64 &&
              (COFF->getCharacteristics() & llvm::COFF::IMAGE_FILE_DLL))
      << "expected an x64 vcruntime140.dll";
  ASSERT_FALSE(Images.empty());
  std::string Original;
  for (const auto &[Index, Image] : llvm::enumerate(Images)) {
    SCOPED_TRACE(Image);
    std::string Printed, Errors;
    ASSERT_EQ(
        runUnderWine(Tools, Image, Dir, Printed, Errors, WineVCRuntime::Native),
        0)
        << Printed << Errors;
    if (Index == 0) {
      ASSERT_TRUE(llvm::StringRef(Printed).ends_with(LastLines.str() + "\n"))
          << Printed;
      Original = Printed;
    } else {
      EXPECT_EQ(Printed, Original);
    }
  }
}

/// Builds \p P, exports it whole in both views, builds each export at three
/// levels, and compares each run to the original with the same runtime.
void expectExportsRunAsOriginal(const Program &P,
                                llvm::StringRef NativeLastLines = {}) {
#if !defined(__linux__) || !defined(__x86_64__)
  GTEST_SKIP() << "runs Windows programs under Wine on x86-64 Linux";
#else
  const bool X86 = P.For == Machine::X86;
  std::string Missing;
  const std::optional<Lane> Tools = findLane(NEVERD_TEST_CLANG, Missing);
  if (!Tools)
    GTEST_SKIP() << Missing;
  const Scratch Dir("neverd-seh-source-run");
  ASSERT_FALSE(Dir.Path.empty());
  const std::string Include = Dir.file("include");
  ASSERT_TRUE(writeHeaders(Include));
  std::vector<std::string> Libraries;
  ASSERT_EQ(makeImportLibraries(*Tools, Dir,
                                X86 ? llvm::ArrayRef<ImportLibrary>(Imports32)
                                    : Imports,
                                Libraries, P.For),
            "");
  if (!X86 && !llvm::is_contained(P.Files, "seh_own_unwind.s"))
    ASSERT_EQ(makeImportLibraries(*Tools, Dir, UnwindImport, Libraries), "");

  std::string Output;
  const auto Compile = [&](const std::string &In, const std::string &Object,
                           llvm::StringRef Level) {
    std::vector<std::string> Args = targetArguments(P.For);
    Args.insert(Args.end(),
                {"-fms-extensions", "-fasync-exceptions",
                 "-fno-strict-aliasing", "-Wno-everything", "-isystem", Include,
                 Level.str(), "-c", In, "-o", Object});
    if (P.CheckFormat) {
      Args.push_back("-Werror=format");
      Args.push_back("-Werror=format-extra-args");
    }
    return run(Tools->Clang, Args, Dir, Output);
  };
  const std::string Original = Dir.file("original.exe");
  const auto Link = [&](const std::vector<std::string> &Objects,
                        const std::string &Entry, const std::string &Image) {
    std::vector<std::string> Args{"-nologo", "-nodefaultlib", "-entry:" + Entry,
                                  "-subsystem:console", "-out:" + Image};
    // The table of x86 handlers needs a note clang gives no assembler text.
    if (X86)
      Args.push_back("-safeseh:no");
    // Wine can map both programs at their preferred base. Give the new
    // program a different one so that a stale PE address cannot work by
    // landing on the same data by accident.
    if (Image != Original)
      Args.push_back(X86 ? "-base:0x600000" : "-base:0x160000000");
    Args.insert(Args.end(), Objects.begin(), Objects.end());
    Args.insert(Args.end(), Libraries.begin(), Libraries.end());
    return run(Tools->Link, Args, Dir, Output);
  };

  const std::string ShimSource = Dir.file("shims.c");
  const std::string Shim = Dir.file("shims.obj");
  ASSERT_TRUE(writeFile(ShimSource, Shims));
  ASSERT_EQ(Compile(ShimSource, Shim, "-O1"), 0) << Output;

  std::vector<std::string> Objects{Shim};
  for (const std::string &File : P.Files) {
    Objects.push_back(Dir.file(File + ".obj"));
    ASSERT_EQ(Compile(std::string(NEVERD_SEH_FIXTURE_DIR "/") + File,
                      Objects.back(), P.Level),
              0)
        << Output;
  }
  ASSERT_EQ(Link(Objects, "mainCRTStartup", Original), 0) << Output;
  std::string Want, Errors;
  ASSERT_EQ(runUnderWine(*Tools, Original, Dir, Want, Errors), 0)
      << Want << Errors;
  ASSERT_TRUE(llvm::StringRef(Want).ends_with(P.LastLine + "\n")) << Want;
  const std::optional<std::string> Entry = entryFunction(Original);
  ASSERT_TRUE(Entry.has_value());

  std::vector<std::string> Images{Original};
  for (const bool LLVMC : {false, true}) {
    SCOPED_TRACE(LLVMC ? "LLVM C" : "HighC");
    const std::string Stem = LLVMC ? "llvm" : "high";
    const std::string C = Dir.file(Stem + ".c");
    std::vector<std::string> Decompile{"decompile", "--language=c", "-o", C};
    if (LLVMC)
      Decompile.push_back("--llvm");
    Decompile.push_back(Original);
    ASSERT_EQ(run(NEVERD_BINARY, Decompile, Dir, Output), 0) << Output;
    const auto Buffer = llvm::MemoryBuffer::getFile(C);
    ASSERT_TRUE(static_cast<bool>(Buffer));
    const llvm::StringRef Source = (*Buffer)->getBuffer();
    // A function the export leaves out, or prints without its handlers.
    for (const char *Loss :
         {"neverd.not-decompiled", "neverd.seh: not lowered", "#error"})
      EXPECT_FALSE(Source.contains(Loss)) << Loss << "\n" << Source.str();
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE(Level);
      const std::string Object = Dir.file(Stem + Level + ".obj");
      const std::string Image = Dir.file(Stem + Level + ".exe");
      ASSERT_EQ(Compile(C, Object, Level), 0) << Output << Source.str();
      ASSERT_EQ(Link({Object, Shim}, *Entry, Image), 0) << Output;
      std::string Printed;
      EXPECT_EQ(runUnderWine(*Tools, Image, Dir, Printed, Errors), 0)
          << Printed << Errors;
      EXPECT_EQ(Printed, Want) << Source.str();
      Images.push_back(Image);
    }
  }
  if (P.For == Machine::X64)
    replayWithNativeRuntime(*Tools, Dir, Images,
                            NativeLastLines.empty()
                                ? llvm::StringRef(P.LastLine)
                                : NativeLastLines);
#endif
}

/// `goto`s out of `__finally` blocks: one to a place inside the `__try`
/// around it and two outside, whose handler runs first, and a handler that
/// has a `__try` with a jumping `__finally` of its own.
TEST(SEHSourceRuns, JumpsOutOfFinallyBlocksGoWhereTheyGoInTheOriginal) {
  expectExportsRunAsOriginal(
      {{"seh_local_unwinds.c", "seh_local_unwinds.s"}, "2 3 3: 2001 000e9c07"});
}

/// The same program with the unwind routine linked into it, as every image
/// built with the static C runtime has it: only its code identifies it.
TEST(SEHSourceRuns, AnUnwindRoutineOfTheImageItselfRunsTheSameHandlers) {
  expectExportsRunAsOriginal(
      {{"seh_local_unwinds.c", "seh_local_unwinds.s", "seh_own_unwind.s"},
       "2 3 3: 2001 000e9c07"});
}

/// What a function finds in its registers where such a jump resumes it: in the
/// one a call returns its result in what the runtime leaves there, and in one
/// that calls preserve what the code the exception ended had there. Code that
/// only the jump reaches reads them, code the function's own flow reaches as
/// well, and an `__except` body.
TEST(SEHSourceRuns, AResumedFunctionFindsWhatTheRuntimeLeavesInRegisters) {
  // A caught access violation contributes the low byte 5 of 0xc0000005.
  // A local unwind to the very same instruction contributes zero.
  expectExportsRunAsOriginal(
      {{"seh_resume_registers.c", "seh_resume_registers.s"}, "handled 9 1: 41"},
      "handled 9 0: 540\nhandled 9 1: 41");
}

TEST(SEHSourceRuns, VariadicCallsKeepTheFormatAndUntouchedWords) {
  expectExportsRunAsOriginal({{"seh_variadic_format.c"}, "146 76 32 1092"});
}

/// Scopes in the part of a function laid out apart from its entry, a filter
/// that ends the program, and a guarded `__fastfail`.
TEST(SEHSourceRuns, APartLaidOutApartKeepsItsScopes) {
  expectExportsRunAsOriginal(
      {{"seh_split.c", "seh_split.s"}, "stopped by the filter"});
}

/// A switch in a `__try` whose index a callee may have changed, through a
/// table of image-relative addresses.
TEST(SEHSourceRuns, ASwitchWithAnUnprovedIndexRunsInItsTry) {
  expectExportsRunAsOriginal({{"seh_switch.c", "seh_switch.s"}, "5 9: -1"});
}

/// Reads whose value nobody uses, writes of what is there, and the values a
/// handler finds of a function that faults between two changes of them.
TEST(SEHSourceRuns, AFaultShowsWhatTheOriginalDidBeforeIt) {
  expectExportsRunAsOriginal({{"seh_faults.c"}, "pointer 2 1001"});
}

/// The same with an original that keeps every variable in its frame.
TEST(SEHSourceRuns, AFaultShowsWhatAnUnoptimizedOriginalDidBeforeIt) {
  expectExportsRunAsOriginal({{"seh_faults.c"}, "pointer 2 1001", "-O0"});
}

/// Divisions, repeated string operations and atomic updates, which are
/// several steps in LLVM IR and in C: what follows them stays guarded, and
/// each fault has the code of the original's. Sixteen bytes at once, which a
/// plain object of C moves only where it is aligned.
TEST(SEHSourceRuns, WhatFollowsAGuardedOperationStaysGuarded) {
  for (const char *Level : {"-O0", "-O1"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_operations.c"}, "stopped 0 -1 -2", Level});
  }
}

/// Callers that keep values over a callee whose handler takes a fault, which
/// a rebuild may expand in them.
TEST(SEHSourceRuns, CallersKeepTheirValuesOverAFault) {
  expectExportsRunAsOriginal({{"seh_callers.c"}, "loop 100"});
}

/// Jumps out of a `__try`, handlers that branch, loop and leave for several
/// places, and jump tables only a handler reaches.
TEST(SEHSourceRuns, HandlersGoWhereTheyGoInTheOriginal) {
  for (const char *Level : {"-O0", "-O1"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal({{"seh_flow.c"}, "sum 770", Level});
  }
}

/// Filters that alone read, or that write, locals of the function they
/// belong to.
TEST(SEHSourceRuns, FiltersReadTheFrameOfTheirFunction) {
  for (const char *Level : {"-O0", "-O1"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal({{"seh_filters.c"}, "  = 4", Level});
  }
}

/// A filter can change a parameter that only another filter or a clean-up
/// reads. A clean-up may in turn share a local with a filter of its own.
TEST(SEHSourceRuns, ACallbackReadsWhatAnotherCallbackWrote) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_shared_values.c"},
         "unwind 3 12\n"
         "byte 1122a744 1122a744 5544a722 5544a722\n"
         "high 55667788 1122ee44 1122ee44 55667788 4433ee11 4433ee11",
         Level});
  }
}

TEST(SEHSourceRuns, AFilterCanBorrowBytesInAnAlignedParent) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_filter_borrow.c"},
         "slot 1122330b55667788\nslot fault 1122334455a57788\n"
         "normal 1122330b55667788\nfilter 117a334455a57788\n"
         "touch 1122330b55668b88\nboth 118e334455a58b88\n"
         "two 1122330b55667788\nrecord 0\npair 11cf334455a57788\nrecord 207\n"
         "copy 11cf330b55667788\nrecord 207\nbefore 11cf334455a57788\nrecord "
         "207\nread 55667788\nread fault cf55a57788",
         Level,
         Machine::X86,
         /*CheckFormat=*/true});
  }
}

TEST(SEHSourceRuns, AHandlerFollowsTheReplacedPointer) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_replaced_pointer.c"},
         "normal 5566cd88112233ab\nbefore "
         "5566778811a53344\nafter 55a57788112233ab\n"
         "filtered cd000000ab\nfirst 55667788e1a53344\n"
         "second a5a57788000000ab\n"
         "compare 5566778811a53344\nchosen 0\n"
         "compare 5566778800a500ab\nchosen 1\n"
         "select normal ab00000001\n"
         "select before 11a5334400000000\n"
         "select after a500ab00000001\n"
         "same 556677881122cd44\nnext 5566cd8811223344\n"
         "same fault 5566778811a53344\nnext fault 55a5778811223344\n"
         "mixed first 556677883322cd18\nmixed second 3366cd1811223344\n"
         "mixed fault 33a5771811223344",
         Level,
         Machine::X86,
         /*CheckFormat=*/true});
  }
}

TEST(SEHSourceRuns, AFilterCanInspectAndUpdateTheSelectedWord) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_inspected_pointer.c"},
         "normal 55667788ddee3300\nseen 0\n"
         "before d3a57788ddeeff00\nseen 51\n"
         "after 55667788d3a5ff00\nseen 124\n"
         "old d3a5778800000000\nnew 5566778800000001\n"
         "joined 0 51 0 1122184455663388 99aabbccddeeff00\n"
         "joined 0 51 1 1122184455667788 99aabbccddee3300\n"
         "joined 24 42 0 11221844d3a53388 99aabbccddeeff00\n"
         "joined 124 42 1 1122184455667788 99aabbccd3a53300",
         Level,
         Machine::X86,
         /*CheckFormat=*/true});
  }
}

TEST(SEHSourceRuns, AFilterReturnsOneWordAndItsParentReturnsTwo) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_shared_values.c"},
         "normal b 0 0\n"
         "high 55667788 1122ee44 1122ee44 55667788 4433ee11 4433ee11",
         Level,
         Machine::X86,
         /*CheckFormat=*/true});
  }
}

TEST(SEHSourceRuns, OutOfLineFiltersReadOnlyTheirInstallersFrame) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_filter_entry.c"},
         "first 6 5\ngood 17 0 0\ncaught 1122a744 1122a744 1122a744\n"
         "plain 11 11223344 0\npair 55667788 4433ee11 4433ee11",
         Level,
         Machine::X86,
         /*CheckFormat=*/true});
  }
}

/// Programs about one side of scopes each, on both machines: a table lists
/// the scopes of an x64 function by its code, and x86 code links a record into
/// a chain on the stack and numbers the scope it is in there.
void expectBothMachinesRunAsOriginal(const std::string &File,
                                     const std::string &LastLine) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal({{File}, LastLine, Level, For});
    }
}

/// Filters that are more than a comparison: they change locals before they
/// answer, call with a local's address, fill structures only they use, and read
/// parts of registers. A filter printed as a function of its own keeps its
/// locals in memory unless it is optimized like any other function.
TEST(SEHSourceRuns, FiltersComputeWhatTheOriginalsDo) {
  expectBothMachinesRunAsOriginal("seh_filter_values.c", "seen 905 trace 4");
}

/// Scopes of every kind, within each other and in loops, and exceptions a
/// filter or a termination handler raises itself.
TEST(SEHSourceRuns, ScopesOfEveryKindRunTheirHandlers) {
  expectBothMachinesRunAsOriginal("seh_scopes.c", "raised 5525 4165");
}

/// Variables a termination handler changes. The code behind it reads them in
/// the registers the handler left them in.
TEST(SEHSourceRuns, TheCodeBehindATerminationHandlerReadsWhatItLeft) {
  expectBothMachinesRunAsOriginal("seh_finally_values.c", "looped 5: 5302");
}

/// Every way out of a scope runs its termination handler once: falling out of
/// it, a jump, a return and an exception. Clang copies the handler's body to
/// the ways it can, and the routines the body calls are called elsewhere too.
TEST(SEHSourceRuns, EachWayOutRunsATerminationHandlerOnce) {
  expectBothMachinesRunAsOriginal("seh_finally_ways.c",
                                  "6 8: 335 trace 121212, -100 trace 56");
}

/// Switches through tables in code only the runtime enters.
TEST(SEHSourceRuns, HandlersSwitchThroughTables) {
  expectBothMachinesRunAsOriginal("seh_table_handlers.c",
                                  "looped 2158 44 trace 57");
}

/// What a call finds on the stack of an x86 program, where every argument is a
/// word there: words pushed before the call that computes the next one, lists
/// of arguments that are handed on, structures passed by value.
TEST(SEHSourceRuns, CallsFindTheirWordsOnTheStack) {
  for (const char *Level : {"-O0", "-O1"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"call_words.c"}, "fast 1606 hidden 9 handed 9", Level, Machine::X86});
  }
}

/// Arguments on the stack of functions whose handlers go on in a loop: there
/// the frame's address joins the one the handler starts with. Unoptimized code
/// reaches the frame through its frame register.
TEST(SEHSourceRuns, ALoopWithAHandlerKeepsTheArgumentsOnTheStack) {
  for (const char *Level : {"-O0", "-O1"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_stack_arguments.c"}, "by address 1028", Level});
  }
}

/// Handlers that use the arguments on the stack of their function, as MSVC's
/// do: ones the function never reads itself, and ones it reads after a handler
/// has changed them. The handler with a `__try` of its own is not followed.
TEST(SEHSourceRuns, HandlersShareTheArgumentsOnTheStackOfTheirFunction) {
  expectExportsRunAsOriginal(
      {{"seh_handler_arguments.c", "seh_handler_arguments.s"},
       "filter, passed on"});
}

/// Scopes that meet at a call's return address, in the tables Clang wrote until
/// LLVM 20: a range ends one byte past the return address of its last call. The
/// call that stands there is outside, and two records of one `__try` meet the
/// same way.
TEST(SEHSourceRuns, AScopeEndsAtTheReturnAddressOfItsLastCall) {
  expectExportsRunAsOriginal(
      {{"seh_meeting_scopes.c", "seh_meeting_scopes.s"}, "done"});
}

/// Allocations of a computed size in functions with scopes. Clang makes room
/// around each call of such a function, in its handlers too, so a handler
/// resumes with one of several stack pointers and only the frame register
/// says where the frame is. One allocation lies between two scopes.
TEST(SEHSourceRuns, AnAllocationOfAComputedSizeKeepsItsScopes) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_alloca.c", "seh_chkstk.s"}, "  = 999", Level});
  }
}

/// A table beginning with printable text is still one object when passed,
/// copied, stored or indexed beyond its first terminator. An interior
/// pointer returned or saved separately sees a later change through either
/// alias, including when the reader is the external printf.
TEST(SEHSourceRuns, DataTablesKeepTheBytesAfterTheirFirstText) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal(
          {{"image_text_tables.c", "image_address_roots.c"},
           "held 850 850 850\nvia 1 1 Xcd Xcd\npick 1 XYd XYd\npick 1 mZo mZo\n"
           "roots kept 863 16 13\ndefault 1 67 1 93\n"
           "part kept 1 1\npart pt 1 1\npart lue 1 1\npart e 1 1\n"
           "cell 4 1 1 1\n"
           "cell 12 9 1 1\n"
           "cell 33 44 1 1\n"
           "cell 80 128 1 1\n"
           "slot kept 65 1 1 ept 67 1 1\n"
           "slot pt 67 1 1 ept 67 1 1\n"
           "spilled 1 67 1 68\n"
           "optional none 0 0 0\n"
           "optional ept 67 1 1\n"
           "chosen other 3\nchosen ept 4\nqueries 4\n"
           "request 1 67 1 16 1 6\n"
           "replace 1 35 1 67 1 56 2\n"
           "exchange 1 67 1 17 1 29 1 16 2\n"
           "after 1 67 1 23 4\n"
           "index 0 kept 65 1 1\nindex 2 pt 67 1 1\n"
           "index 3 t 68 1 1",
           Level,
           For});
    }
}

/// A returned pointer and a slot overwritten by the same call can name
/// different strings or the same bytes inside a writable character array.
TEST(SEHSourceRuns, ACallbackWritesThroughARelocatedTable) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal({{"callback_text.c"},
                                  "1 1 0 AXpha brMvo AXpha\n"
                                  "0 1 1 BrMvo AYNha AYNha\n"
                                  "1 1 1 CZOvo CZOvo CZOvo",
                                  Level,
                                  For,
                                  /*CheckFormat=*/true});
    }
}

/// An indirect callee may replace a pointer in its caller's frame. Exercise
/// both choices with two words and with all three pointers aliasing one.
TEST(SEHSourceRuns, ACallbackCanReplaceThePointerInItsCallersFrame) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal({{"callback_swap.c", "callback_slot.c"},
                                  "1 3 1 1122184455617783 99b8bbccddee3300\n"
                                  "3 8 0 1130334455663383 99aa18ccdde9ff00\n"
                                  "4 15 0 1130184455613383 99aabbccddeeff00\n"
                                  "6 15 0 1130184455613383 99aabbccddeeff00",
                                  Level,
                                  For,
                                  /*CheckFormat=*/true});
    }
}

/// A callback faults either before or after it replaces the pointee
/// of a stack argument. The filter and handler must see the same slot.
static void checkCallbackFilter(Machine For) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal({{"callback_filter.c", "callback_slot.c"},
                                "0 3 1 1122184455617783 99b8bbccddee3300\n"
                                "0 15 0 1130184455613383 99aabbccddeeff00\n"
                                "124 42 1 1122184455667788 99d3bbccdda5ff00\n"
                                "24 42 0 11d3184455a57788 99aabbccddeeff00\n"
                                "51 42 0 11d3334455a57788 99aabbccddeeff00",
                                Level,
                                For,
                                /*CheckFormat=*/true});
  }
}

TEST(SEHSourceRuns, AWin64FilterSeesTheSlotAtTheFaultingLoad) {
  checkCallbackFilter(Machine::X64);
}

TEST(SEHSourceRuns, AnAlignedFilterSeesTheSlotAtTheFaultingLoad) {
  checkCallbackFilter(Machine::X86);
}

TEST(SEHSourceRuns, TheFifthArgumentCanBeANullCallback) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal({{"callback_optional.c"},
                                  "17 3 1 11223344550f7788 990bbbccddeeff00\n"
                                  "17 7 0 110b3344550f7788 99aabbccddeeff00",
                                  Level,
                                  For,
                                  /*CheckFormat=*/true});
    }
}

TEST(SEHSourceRuns, TwoCallbacksShareASlotAcrossAFault) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal(
          {{"callback_repeat.c", "callback_slot.c"},
           "0 6 3 0 1130334418663399 74a318ccddecff0b\n"
           "0 15 15 0 7439184418643392 99aabbccddeeff00\n"
           "51 6 42 0 11d3334418a57799 74a318ccddebff00\n"
           "24 15 42 0 74d3184418a57799 99aabbccddeeff00\n"
           "151 6 42 1 1122334418667799 74d3bbccdda5ff00\n"
           "51 15 42 0 74d3334418a57799 99aabbccddeeff00",
           Level,
           For,
           /*CheckFormat=*/true});
    }
}

/// On a fault in the callback, read the updated slot from the filter
/// and the handler. A normal return performs a different set of writes.
TEST(SEHSourceRuns, AFilterReadsTheSlotTheCallbackReplaced) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal({{"callback_report.c", "callback_slot.c"},
                                  "0 3 1 1122184455617783 99b8bbccddee3300\n"
                                  "0 15 0 1130184455613383 99aabbccddeeff00\n"
                                  "124 42 1 1122184455667788 99d3bbccdda5ff00\n"
                                  "24 42 0 11d3184455a57788 99aabbccddeeff00\n"
                                  "51 42 0 11d3334455a57788 99aabbccddeeff00",
                                  Level,
                                  For,
                                  /*CheckFormat=*/true});
    }
}

TEST(SEHSourceRuns, OnlyOnePrintfPathPassesAStackWord) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal({{"printf_paths.c"},
                                  "wide   -31 42 110b334455667788\n"
                                  "short   -7 23\n"
                                  "wide  81 127 11d0334455667788\n"
                                  "counts 36 18 33",
                                  Level,
                                  For,
                                  /*CheckFormat=*/true});
    }
}

/// A byte result can follow a call that did not define RAX. The same byte
/// write on a word result must preserve everything above it.
TEST(SEHSourceRuns, AByteWriteKeepsExactlyTheResultItsCallerReads) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal({{"result_byte.c", "result_byte.s"},
                                "views 13 13 1805 3 2829 5 4",
                                Level});
  }
}

/// Both the guarded read and the handler hand four integers and a callback
/// to a function that uses the return value of its one indirect call.
TEST(SEHSourceRuns, AdjustingTheResultKeepsTheArgumentsOfTheCallback) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal({{"seh_forward_result.c"},
                                  "86 269 1234567900000000 800000000000010d",
                                  Level,
                                  For,
                                  /*CheckFormat=*/true});
    }
}

/// The ordinary call and the handler leave three words in place. Two
/// direct jumps and two paths through a shared block pass different
/// numbers of words to the same prologue. A separate entry takes one
/// stack word from its direct caller and three from a tail jump.
/// The caller or wrapper may prepare words before a block boundary.
/// Updates to DL, R8B and R8W leave the high bytes of the words live.
TEST(SEHSourceRuns, PassingWordsToALocalVariadicRoutine) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal(
        {{"seh_variadic_words.c", "seh_variadic_jumps.s"},
         "111 484 3306 17\n"
         "476 239 23\n"
         "149 1916 734\n"
         "492 111\n"
         "1185092 23 10661156 239\n"
         "10785572 239\n"
         "10661156 239\n"
         "16595 81 31402 189\n"
         "476 81 1513 189\n"
         "476 81 494 63\n"
         "476 81 464 63\n"
         "476 11060 476 4660\n"
         "2988586204 305419937 3556831198 72705731",
         Level});
  }
}

/// Unoptimized wrappers can save and reload every argument. An optimized
/// wrapper can use the incoming registers directly, then reuse one for a
/// different purpose as soon as the callback returns.
TEST(SEHSourceRuns, SavingTheResultKeepsTheArgumentsOfTheCallback) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal({{"seh_saved_result.c"},
                                "64 59 59 59 349 344 84 84\n"
                                "105 58 2147483648 112\n"
                                "168 77 158 76\n"
                                "106 56 14 8 33\n"
                                "140 57 92 2147483648 14\n"
                                "140 57 121 11 14\n"
                                "111 48 110 48 93 92 14\n"
                                "220 59 102 2147483648 17\n"
                                "110 49 110 49 61 2147483648 19\n"
                                "113 54 30 4\n"
                                "110 20 61 2147483648 12 110 20 14 8 19\n"
                                "narrow 101 85 84 305419896\n"
                                "both 119 49 140 53\n"
                                "less 114 49 12 4294967285 4294967266",
                                Level});
  }
}

/// Tables a function reaches at their distance from the base of the image,
/// as MSVC's code does: with the index in the same operand, with the distance
/// added to the index first, a table of bytes, a word at its distance alone,
/// a register that holds the base through the joins of a loop and in a
/// function with a handler, and a switch through a table of bytes and one of
/// addresses. A rebuilt image holds each table elsewhere.
TEST(SEHSourceRuns, TablesAtADistanceFromTheImageBaseMoveWithTheImage) {
  expectExportsRunAsOriginal(
      {{"image_tables.c", "image_tables.s"}, "total 2000239527"});
}

/// x87 code in a function, in its handler and at a jump out of its `__try`:
/// the state it hands over at each call leaves the frame facts alone.
TEST(SEHSourceRuns, X87CodeKeepsTheFrameItsHandlersRead) {
  expectExportsRunAsOriginal({{"seh_x87.c", "seh_x87.s"}, "9: 200 144"});
}

/// A separate caller varies the number of bytes copied from each argument.
/// Each output word keeps its own remaining bytes.
TEST(SEHSourceRuns, ThreeCopiesKeepTheirSourcesAndTheRestOfEachDestination) {
  for (const Machine For : {Machine::X64, Machine::X86})
    for (const char *Level : {"-O0", "-O1", "-O2"}) {
      SCOPED_TRACE((For == Machine::X86 ? "x86 " : "x64 ") +
                   std::string(Level));
      expectExportsRunAsOriginal(
          {{"frame_copy_words.c", "frame_three_sizes.c"},
           "0 aabbccddeeff0011 bbccddee12345678 5577991133557799\n"
           "1 aabbccddeeff0009 bbccddee123456ef 55779911335577e5\n"
           "4 aabbccdd06070809 bbccddee90abcdef 55779911b2c3d4e5\n"
           "7 aa03040506070809 bb34567890abcdef 558f90a1b2c3d4e5\n"
           "8 0203040506070809 1234567890abcdef 7e8f90a1b2c3d4e5",
           Level,
           For});
    }
}

/// Objects of a frame whose callees go on from the byte they get the address
/// of: past a member, back to the start of its record, along an array, and to
/// what only they touch. An export holds the objects apart, and without what
/// else the original's frame had.
TEST(SEHSourceRuns, CalleesFindTheObjectsOfAFrame) {
  for (const char *Level : {"-O0", "-O1", "-O2"}) {
    SCOPED_TRACE(Level);
    expectExportsRunAsOriginal({{"frame_objects.c"}, "many 60 549", Level});
  }
}

} // namespace

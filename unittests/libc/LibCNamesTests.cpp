//===- LibCNamesTests.cpp - Unit tests for LibCNames ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/libc/LibCComplex.h"
#include "neverd/libc/LibCExceptionRuntime.h"
#include "neverd/libc/LibCFortify.h"
#include "neverd/libc/LibCMath.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/libc/LibCStartup.h"
#include "neverd/libc/MinGWHeaderFunctions.h"
#include "neverd/libc/WindowsCRT.h"
#include "neverd/libc/WindowsPrintf.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

#include <gtest/gtest.h>
#include <map>
#include <math.h>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::libc;

// =====================================================================
// varArgFixedCount — pattern matching for *printf / *scanf
// =====================================================================

TEST(VarArgFixedCount, PrintfFamily1Fixed) {
  EXPECT_EQ(varArgFixedCount("printf", LibCVariant::GNU), 1u);
  EXPECT_EQ(varArgFixedCount("scanf", LibCVariant::GNU), 1u);
  EXPECT_EQ(varArgFixedCount("wprintf", LibCVariant::GNU), 1u);
  EXPECT_EQ(varArgFixedCount("wscanf", LibCVariant::GNU), 1u);
}

TEST(VarArgFixedCount, PrintfFamily2Fixed) {
  EXPECT_EQ(varArgFixedCount("fprintf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("fscanf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("sprintf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("sscanf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("dprintf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("asprintf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("fwprintf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("fwscanf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("swscanf", LibCVariant::GNU), 2u);
}

TEST(VarArgFixedCount, PrintfFamily3Fixed) {
  EXPECT_EQ(varArgFixedCount("snprintf", LibCVariant::GNU), 3u);
  EXPECT_EQ(varArgFixedCount("snwprintf", LibCVariant::GNU), 3u);
  // C99 swprintf(buf, size, fmt, ...) has same shape as snprintf
  EXPECT_EQ(varArgFixedCount("swprintf", LibCVariant::GNU), 3u);
}

TEST(VarArgFixedCount, SQLiteFormattersFollowTheirDeclaredOrder) {
  for (auto Variant : {LibCVariant::GNU, LibCVariant::Windows}) {
    EXPECT_EQ(varArgFixedCount("sqlite3_mprintf", Variant), 1u);
    EXPECT_EQ(varArgFixedCount("sqlite3_snprintf", Variant), 3u);
    EXPECT_EQ(varArgFixedParamKind("sqlite3_snprintf", 0, Variant),
              VarArgFixedParamKind::Integer);
    EXPECT_EQ(varArgFixedParamKind("sqlite3_snprintf", 1, Variant),
              VarArgFixedParamKind::Pointer);
    EXPECT_EQ(varArgFixedParamKind("sqlite3_snprintf", 2, Variant),
              VarArgFixedParamKind::Pointer);
    for (auto Name : {"sqlite3_vmprintf", "sqlite3_vsnprintf"}) {
      EXPECT_TRUE(isVaListConsumer(Name));
      EXPECT_EQ(varArgFixedCount(Name, Variant), 0u);
    }
  }
}

TEST(VarArgFixedCount, UCRTCommonConsumersKeepTheirVaListArgument) {
  for (const auto *Routine :
       {"__stdio_common_vfprintf", "__stdio_common_vfscanf",
        "__stdio_common_vswscanf", "__stdio_common_vfprintf_p",
        "__stdio_common_vsnprintf_s", "__conio_common_vcprintf",
        "__conio_common_vcwprintf", "__conio_common_vcprintf_s",
        "__conio_common_vcprintf_p", "__conio_common_vcscanf_s"}) {
    for (const auto *Prefix : {"", "_o_"}) {
      const std::string Name = std::string(Prefix) + Routine;
      EXPECT_EQ(varArgFixedCount(Name, LibCVariant::Windows), 0u) << Name;
      EXPECT_TRUE(isVaListConsumer(Name)) << Name;
    }
  }
  EXPECT_EQ(varArgFixedCount("printf", LibCVariant::Windows), 1u);
}

TEST(VarArgFixedCount, MicrosoftPrefixesKeepCapacityAndCountOnlyContracts) {
  for (const auto Name : {"_snprintf", "_snwprintf", "_snscanf", "_snwscanf"}) {
    EXPECT_EQ(varArgFixedCount(Name, LibCVariant::Windows), 3u) << Name;
    EXPECT_EQ(varArgFixedParamKind(Name, 0, LibCVariant::Windows),
              VarArgFixedParamKind::Pointer);
    EXPECT_EQ(varArgFixedParamKind(Name, 1, LibCVariant::Windows),
              VarArgFixedParamKind::Integer);
    EXPECT_EQ(varArgFixedParamKind(Name, 2, LibCVariant::Windows),
              VarArgFixedParamKind::Pointer);
    EXPECT_EQ(varArgFixedParamKind(Name, 3, LibCVariant::Windows),
              VarArgFixedParamKind::Unknown);
  }
  for (const auto Name : {"_scprintf", "_scwprintf"}) {
    EXPECT_EQ(varArgFixedCount(Name, LibCVariant::Windows), 1u) << Name;
    EXPECT_EQ(varArgFixedParamKind(Name, 0, LibCVariant::Windows),
              VarArgFixedParamKind::Pointer);
    EXPECT_EQ(varArgFixedParamKind(Name, 1, LibCVariant::Windows),
              VarArgFixedParamKind::Unknown);
  }
}

TEST(VarArgFixedCount, WindowsWideFormattersNeedTheirDeclarationContext) {
  // The WDK has (buffer, format, ...), the ISO CRT (buffer, count, format,
  // ...). PE alone cannot select either or forward to a guessed vswprintf.
  EXPECT_EQ(varArgFixedCount("swprintf", LibCVariant::Windows), 0u);
  EXPECT_EQ(varArgFixedParamKind("swprintf", 1, LibCVariant::Windows),
            VarArgFixedParamKind::Unknown);
  EXPECT_FALSE(vaListParameter("vswprintf", LibCVariant::Windows));
  const LibCVariadicForward *Forward = libcVariadicForward("swprintf");
  ASSERT_NE(Forward, nullptr);
  EXPECT_FALSE(variadicIn(*Forward, LibCVariant::Windows));
  EXPECT_TRUE(variadicIn(*Forward, LibCVariant::GNU));
  EXPECT_EQ(varArgFixedCount("swprintf", LibCVariant::GNU), 3u);
  EXPECT_EQ(vaListParameter("vswprintf", LibCVariant::GNU), 3u);
}

TEST(LibCArity, WindowsComplexRecordsNeedTheirFullABIType) {
  for (const auto &Entry : kComplexArity) {
    EXPECT_FALSE(libcArity(Entry.Name, LibCVariant::Windows)) << Entry.Name;
    ASSERT_TRUE(libcArity(Entry.Name, LibCVariant::GNU)) << Entry.Name;
    EXPECT_EQ(libcArity(Entry.Name, LibCVariant::GNU)->FpArgs,
              Entry.Arity.FpArgs)
        << Entry.Name;
  }
  ASSERT_TRUE(libcArity("hypot", LibCVariant::Windows));
  EXPECT_EQ(libcArity("hypot", LibCVariant::Windows)->FpArgs, 2u);
}

// Fortified _FORTIFY_SOURCE variants: __<name>_chk prepend guard arguments
// (flag, and for the buffer forms the dest/object size) before the format.
// The caller strips at most one leading '_' (a Mach-O prefix), so the matcher
// must accept both "__snprintf_chk" (Mach-O) and "_snprintf_chk" (ELF
// over-strip) by normalizing every leading underscore.
TEST(VarArgFixedCount, FortifiedChkVariants) {
  // Mach-O form (one '_' already stripped from "___snprintf_chk").
  EXPECT_EQ(varArgFixedCount("__printf_chk", LibCVariant::GNU),
            2u); // flag, fmt
  EXPECT_EQ(varArgFixedCount("__fprintf_chk", LibCVariant::GNU),
            3u); // stream, flag, fmt
  EXPECT_EQ(varArgFixedCount("__dprintf_chk", LibCVariant::GNU),
            3u); // fd, flag, fmt
  EXPECT_EQ(varArgFixedCount("__asprintf_chk", LibCVariant::GNU),
            3u); // &buf, flag, fmt
  EXPECT_EQ(varArgFixedCount("__sprintf_chk", LibCVariant::GNU),
            4u); // buf, flag, slen, fmt
  EXPECT_EQ(varArgFixedCount("__snprintf_chk", LibCVariant::GNU),
            5u); // buf, maxlen, flag, slen, fmt
  // ELF form (over-stripped to a single leading '_').
  EXPECT_EQ(varArgFixedCount("_snprintf_chk", LibCVariant::GNU), 5u);
  EXPECT_EQ(varArgFixedCount("_printf_chk", LibCVariant::GNU), 2u);
  // va_list _chk variants are not variadic.
  EXPECT_EQ(varArgFixedCount("__vsnprintf_chk", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("__vsprintf_chk", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("__vprintf_chk", LibCVariant::GNU), 0u);
  // Unknown _chk callees stay non-variadic (e.g. memcpy/strcpy fortified
  // forms).
  EXPECT_EQ(varArgFixedCount("__memcpy_chk", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("__strcpy_chk", LibCVariant::GNU), 0u);
}

// =====================================================================
// varArgFixedCount — POSIX whitelist
// =====================================================================

TEST(VarArgFixedCount, PosixWhitelist) {
  // Every parameter a declaration names before its `...` is fixed: Apple's
  // AArch64 convention passes those in registers and the rest on the stack.
  EXPECT_EQ(varArgFixedCount("open", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("openat", LibCVariant::GNU), 3u);
  EXPECT_EQ(varArgFixedCount("fcntl", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("ioctl", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("execl", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("execlp", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("execle", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("syslog", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("err", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("errx", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("warn", LibCVariant::GNU), 1u);
  EXPECT_EQ(varArgFixedCount("warnx", LibCVariant::GNU), 1u);
  EXPECT_EQ(varArgFixedCount("mq_open", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("sem_open", LibCVariant::GNU), 2u);
}

TEST(VarArgFixedCount, LinuxProcessControlNamesOneInteger) {
  // syscall(number, ...) and prctl(option, ...) read their further
  // arguments as the integer they name requires.
  for (const char *Name : {"syscall", "prctl"}) {
    SCOPED_TRACE(Name);
    EXPECT_TRUE(isKnownFunction(Name));
    EXPECT_EQ(varArgFixedCount(Name, LibCVariant::GNU), 1u);
    EXPECT_EQ(varArgFixedParamKind(Name, 0, LibCVariant::GNU),
              VarArgFixedParamKind::Integer);
    EXPECT_EQ(varArgFixedParamKind(Name, 1, LibCVariant::GNU),
              VarArgFixedParamKind::Unknown);
  }
  EXPECT_STREQ(headerFor("syscall"), "unistd.h");
  // ptrace(request, ...) is variadic only as Linux and Android declare it;
  // Darwin's takes its pid, address and datum fixed, so no call reads its
  // arguments as variadic ones.
  EXPECT_TRUE(isKnownFunction("ptrace"));
  EXPECT_STREQ(headerFor("ptrace"), "sys/ptrace.h");
  EXPECT_EQ(varArgFixedCount("ptrace", LibCVariant::GNU), 0u);
  const LibCVariadicForward *Forward = libcVariadicForward("ptrace");
  ASSERT_NE(Forward, nullptr);
  EXPECT_EQ(Forward->Format, BinaryFormat::ELF);
  EXPECT_EQ(Forward->Count, 3u);
  EXPECT_EQ(libcVariadicForward("syscall")->Format, BinaryFormat::Unknown);
}

TEST(LibCArity, SignalHeaderDeclaresPOSIXSignalRoutines) {
  // A unit that includes <signal.h> takes these routines from it; one it
  // declared from their types would conflict with the header's, as a
  // sigsuspend taking `sigset_t *` with its `const sigset_t *`.
  const struct {
    const char *Name;
    int IntArgs;
  } Routines[] = {{"sigsuspend", 1},  {"sigpending", 1},   {"sigwait", 2},
                  {"sigwaitinfo", 2}, {"sigtimedwait", 3}, {"sigqueue", 3},
                  {"killpg", 2},      {"psignal", 2},      {"psiginfo", 2},
                  {"siginterrupt", 2}};
  for (const auto &Routine : Routines) {
    SCOPED_TRACE(Routine.Name);
    EXPECT_TRUE(isKnownFunction(Routine.Name));
    EXPECT_STREQ(headerFor(Routine.Name), "signal.h");
    const auto Arity = libcArity(Routine.Name, LibCVariant::GNU, 8);
    ASSERT_TRUE(Arity);
    EXPECT_EQ(Arity->IntArgs, Routine.IntArgs);
    EXPECT_EQ(Arity->FpArgs, 0);
  }
}

TEST(VarArgFixedParamKind, OpenPreservesPathAndFlags) {
  EXPECT_EQ(varArgFixedParamKind("open", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("open", 1, LibCVariant::GNU),
            VarArgFixedParamKind::Integer);
  EXPECT_EQ(varArgFixedParamKind("open", 2, LibCVariant::GNU),
            VarArgFixedParamKind::Unknown);
  EXPECT_EQ(varArgFixedParamKind("execl", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("ioctl", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Integer);
}

TEST(VarArgFixedCount, DarwinObjectiveCMessageStubs) {
  // The linker-specialized stub supplies _cmd in x1.  The external call still
  // models that register as part of the fixed prefix so method arguments start
  // at x2 and any true varargs follow the selector's colon-counted arguments.
  EXPECT_EQ(varArgFixedCount("objc_msgSend$length", LibCVariant::GNU), 2u);
  EXPECT_EQ(
      varArgFixedCount("objc_msgSend$stringWithFormat:", LibCVariant::GNU), 3u);
  EXPECT_EQ(varArgFixedCount("objc_msgSend$exceptionWithName:reason:userInfo:",
                             LibCVariant::GNU),
            5u);
  EXPECT_EQ(varArgFixedCount("objc_msgSend$", LibCVariant::GNU), 0u);
}

// =====================================================================
// varArgFixedCount — non-variadic functions should return 0
// =====================================================================

TEST(VarArgFixedCount, NonVariadicReturnsZero) {
  EXPECT_EQ(varArgFixedCount("strlen", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("memcpy", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("malloc", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("free", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("exit", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("read", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("write", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("close", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("puts", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("fopen", LibCVariant::GNU), 0u);
}

TEST(VarArgFixedCount, AllVaListVariantsReturnZero) {
  EXPECT_EQ(varArgFixedCount("vprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vscanf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vfprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vfscanf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vsprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vsscanf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vsnprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vasprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vdprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vwprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vwscanf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vswprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vswscanf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vfwprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vfwscanf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("vsnwprintf", LibCVariant::GNU), 0u);
}

TEST(VaListParameter, FollowsTheVariadicRoutinesFixedParameters) {
  EXPECT_EQ(vaListParameter("vfprintf", LibCVariant::GNU), 2u);
  EXPECT_EQ(vaListParameter("vwarn", LibCVariant::GNU), 1u);
  EXPECT_EQ(vaListParameter("__vsnprintf_chk", LibCVariant::GNU), 5u);
  EXPECT_EQ(vaListParameter("__isoc23_vfscanf", LibCVariant::GNU), 2u);
  // strerror_r's buffer, and a variadic routine's own parameters, are no
  // va_list.
  EXPECT_FALSE(vaListParameter("strerror_r", LibCVariant::GNU).has_value());
  EXPECT_FALSE(vaListParameter("fprintf", LibCVariant::GNU).has_value());
  EXPECT_FALSE(vaListParameter("", LibCVariant::GNU).has_value());
}

TEST(VaListParameter, FormatRolesRequireAnExactUnambiguousRoutine) {
  constexpr auto Windows = LibCVariant::Windows;
  const auto *Wide = libcFormatRoutine("_snwprintf", Windows);
  ASSERT_NE(Wide, nullptr);
  EXPECT_EQ(Wide, libcFormatRoutine("_vsnwprintf", Windows));
  EXPECT_EQ(vaListParameter("_vsnwprintf", Windows), 3u);
  EXPECT_FALSE(vaListParameter("_snwprintf", Windows));
  for (auto Name : {"custom_snwprintf", "swprintf", "vswprintf", "open"})
    EXPECT_FALSE(libcFormatRoutine(Name, Windows)) << Name;
  EXPECT_NE(libcFormatRoutine("vswprintf", LibCVariant::GNU), nullptr);
}

TEST(WindowsPrintf, UsesOnlyExactOutputRoutinesAndPromotedArguments) {
  for (auto Name : {"printf", "sprintf", "_snprintf", "_snwprintf", "wprintf"})
    ASSERT_NE(windowsPrintfRoutine(Name), nullptr) << Name;
  for (auto Name : {"my_printf", "swprintf", "vsnprintf", "_vsnwprintf",
                    "vprintf", "scanf", "sscanf", "wscanf"})
    EXPECT_FALSE(windowsPrintfRoutine(Name)) << Name;

  const auto Args = windowsPrintfArguments(
      "%% %*.*s %ls %p %ld %08I32x %llu %Id %zu %hhu %c", false);
  ASSERT_TRUE(Args);
  const std::string_view Types[] = {
      "int32_t", "int32_t",  "const char *", "const wchar_t *",
      "void *",  "int32_t",  "uint32_t",     "uint64_t",
      "int64_t", "uint64_t", "int32_t",      "int32_t"};
  ASSERT_EQ(Args->size(), std::size(Types));
  for (size_t I = 0; I < Args->size(); ++I)
    EXPECT_EQ((*Args)[I].Type, Types[I]) << I;
  EXPECT_EQ((*Args)[5].Bytes, 4u);
  for (size_t I = 0; I < Args->size(); ++I)
    EXPECT_EQ((*Args)[I].IsLong, I == 5) << I;
  EXPECT_EQ((*Args)[7].Bytes, 8u);
  const auto Strings = windowsPrintfArguments("%s %S %hs %ls %ws", true);
  ASSERT_TRUE(Strings);
  ASSERT_EQ(Strings->size(), 5u);
  EXPECT_EQ((*Strings)[0].Type, "const wchar_t *");
  EXPECT_EQ((*Strings)[1].Type, "const char *");
  EXPECT_EQ((*Strings)[2].Type, "const char *");
  EXPECT_EQ((*Strings)[3].Type, "const wchar_t *");
  EXPECT_EQ((*Strings)[4].Type, "const wchar_t *");
}

TEST(WindowsPrintf, Win32UsesPointerWidthOnlyForPointerSizedConversions) {
  const auto Args = windowsPrintfArguments(
      "%Iu %zu %td %ld %I32x %p %s %*.*ls %lld %I64u %jd", false, 4);
  ASSERT_TRUE(Args);
  const std::string_view Types[] = {
      "uint32_t", "uint32_t",     "int32_t", "int32_t", "uint32_t",
      "void *",   "const char *", "int32_t", "int32_t", "const wchar_t *",
      "int64_t",  "uint64_t",     "int64_t"};
  ASSERT_EQ(Args->size(), std::size(Types));
  for (size_t I = 0; I < Args->size(); ++I) {
    EXPECT_EQ((*Args)[I].Type, Types[I]) << I;
    EXPECT_EQ((*Args)[I].Bytes, I < 10 ? 4u : 8u) << I;
    EXPECT_EQ((*Args)[I].IsLong, I == 3) << I;
  }
  EXPECT_FALSE(windowsPrintfArguments("%p", false, 2));
  EXPECT_FALSE(windowsPrintfArguments("%lld %n", false, 4));
}

TEST(WindowsPrintf, UnsupportedConversionsInvalidateTheEntireContract) {
  for (auto Text : {"%d%", "%d%n", "%d %f", "%2$d", "%*3$d", "%*.*", "%I64s",
                    "%wd", "%Lp", "%q", "%2147483648u"})
    EXPECT_FALSE(windowsPrintfArguments(Text, true)) << Text;
  EXPECT_FALSE(windowsPrintfArguments(std::string_view("%d\0%d", 5), false));
}

TEST(VarArgFixedCount, EmptyAndGarbage) {
  EXPECT_EQ(varArgFixedCount("", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("x", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("__some_internal_func", LibCVariant::GNU), 0u);
}

TEST(VarArgFixedParamKind, PrintfFamilyPreservesScalarParameters) {
  EXPECT_EQ(varArgFixedParamKind("printf", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("dprintf", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Integer);
  EXPECT_EQ(varArgFixedParamKind("dprintf", 1, LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("snprintf", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("snprintf", 1, LibCVariant::GNU),
            VarArgFixedParamKind::Integer);
  EXPECT_EQ(varArgFixedParamKind("snprintf", 2, LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
}

TEST(VarArgFixedParamKind, FortifiedSnprintfShape) {
  constexpr VarArgFixedParamKind Expected[] = {
      VarArgFixedParamKind::Pointer, VarArgFixedParamKind::Integer,
      VarArgFixedParamKind::Integer, VarArgFixedParamKind::Integer,
      VarArgFixedParamKind::Pointer};
  for (unsigned I = 0; I < 5; ++I) {
    EXPECT_EQ(varArgFixedParamKind("___snprintf_chk", I, LibCVariant::GNU),
              Expected[I]);
    EXPECT_EQ(varArgFixedParamKind("snprintf_chk", I, LibCVariant::GNU),
              Expected[I]);
  }
  EXPECT_EQ(varArgFixedParamKind("snprintf_chk", 5, LibCVariant::GNU),
            VarArgFixedParamKind::Unknown);
}

TEST(VarArgFixedParamKind, UnknownSelectorArgumentsStayRecovered) {
  EXPECT_EQ(varArgFixedParamKind("objc_msgSend$stringWithFormat:", 0,
                                 LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("objc_msgSend$stringWithFormat:", 1,
                                 LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("objc_msgSend$stringWithFormat:", 2,
                                 LibCVariant::GNU),
            VarArgFixedParamKind::Unknown);
  EXPECT_EQ(varArgFixedParamKind("not_variadic", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Unknown);
}

// =====================================================================
// isVaListConsumer — the v*printf/v*scanf family and __v*_chk variants
// =====================================================================

TEST(IsVaListConsumer, VPrintfScanfFamily) {
  EXPECT_TRUE(isVaListConsumer("vprintf"));
  EXPECT_TRUE(isVaListConsumer("vfprintf"));
  EXPECT_TRUE(isVaListConsumer("vsprintf"));
  EXPECT_TRUE(isVaListConsumer("vsnprintf"));
  EXPECT_TRUE(isVaListConsumer("vdprintf"));
  EXPECT_TRUE(isVaListConsumer("vasprintf"));
  EXPECT_TRUE(isVaListConsumer("vscanf"));
  EXPECT_TRUE(isVaListConsumer("vfscanf"));
  EXPECT_TRUE(isVaListConsumer("vsscanf"));
  EXPECT_TRUE(isVaListConsumer("vwprintf"));
  EXPECT_TRUE(isVaListConsumer("vfwprintf"));
  EXPECT_TRUE(isVaListConsumer("vswprintf"));
}

TEST(IsVaListConsumer, FortifiedChkVariants) {
  EXPECT_TRUE(isVaListConsumer("vsnprintf_chk"));
  EXPECT_TRUE(isVaListConsumer("vsprintf_chk"));
  EXPECT_TRUE(isVaListConsumer("vprintf_chk"));
  EXPECT_TRUE(isVaListConsumer("vfprintf_chk"));
  EXPECT_TRUE(isVaListConsumer("vdprintf_chk"));
  EXPECT_TRUE(isVaListConsumer("vasprintf_chk"));
}

TEST(IsVaListConsumer, IrregularConsumers) {
  EXPECT_TRUE(isVaListConsumer("vsyslog"));
  EXPECT_TRUE(isVaListConsumer("verr"));
  EXPECT_TRUE(isVaListConsumer("verrx"));
  EXPECT_TRUE(isVaListConsumer("vwarn"));
  EXPECT_TRUE(isVaListConsumer("vwarnx"));
}

TEST(IsVaListConsumer, NotConsumers) {
  // The "..." variadic producers take a format + ellipsis, not a va_list.
  EXPECT_FALSE(isVaListConsumer("printf"));
  EXPECT_FALSE(isVaListConsumer("fprintf"));
  EXPECT_FALSE(isVaListConsumer("snprintf"));
  EXPECT_FALSE(isVaListConsumer("scanf"));
  EXPECT_FALSE(isVaListConsumer("syslog"));
  EXPECT_FALSE(isVaListConsumer("err"));
  EXPECT_FALSE(isVaListConsumer("warn"));
  // Ordinary non-variadic functions.
  EXPECT_FALSE(isVaListConsumer("strlen"));
  EXPECT_FALSE(isVaListConsumer("memcpy"));
  EXPECT_FALSE(isVaListConsumer("vsnprint")); // not a real printf suffix
  EXPECT_FALSE(isVaListConsumer(""));
  EXPECT_FALSE(isVaListConsumer("v"));
}

TEST(LibCArity, ExceptionRuntimeFunctions) {
  auto BeginCatch = libcArity("cxa_begin_catch", LibCVariant::GNU);
  ASSERT_TRUE(BeginCatch.has_value());
  EXPECT_EQ(BeginCatch->IntArgs, 1);
  EXPECT_EQ(BeginCatch->FpArgs, 0);

  auto Throw = libcArity("cxa_throw", LibCVariant::GNU);
  ASSERT_TRUE(Throw.has_value());
  EXPECT_EQ(Throw->IntArgs, 3);
  EXPECT_EQ(Throw->FpArgs, 0);

  auto ObjCThrow = libcArity("objc_exception_throw", LibCVariant::GNU);
  ASSERT_TRUE(ObjCThrow.has_value());
  EXPECT_EQ(ObjCThrow->IntArgs, 1);
  EXPECT_EQ(ObjCThrow->FpArgs, 0);

  auto Cookie = libcArity("security_check_cookie", LibCVariant::GNU);
  ASSERT_TRUE(Cookie.has_value());
  EXPECT_EQ(Cookie->IntArgs, 1);
  EXPECT_EQ(Cookie->FpArgs, 0);
  EXPECT_TRUE(libcArityForSymbol("__security_check_cookie", LibCVariant::GNU)
                  .has_value());
  EXPECT_EQ(
      libcArityForSymbol("__security_check_cookie", LibCVariant::GNU)->IntArgs,
      1);

  auto Raise = libcArity("raise_securityfailure", LibCVariant::GNU);
  ASSERT_TRUE(Raise.has_value());
  EXPECT_EQ(Raise->IntArgs, 1);

  auto GetCurrentProcess = libcArity("GetCurrentProcess", LibCVariant::GNU);
  ASSERT_TRUE(GetCurrentProcess.has_value());
  EXPECT_EQ(GetCurrentProcess->IntArgs, 0);
  EXPECT_EQ(GetCurrentProcess->FpArgs, 0);
  auto Terminate = libcArity("TerminateProcess", LibCVariant::GNU);
  ASSERT_TRUE(Terminate.has_value());
  EXPECT_EQ(Terminate->IntArgs, 2);
  EXPECT_TRUE(libcArityForSymbol("IsProcessorFeaturePresent", LibCVariant::GNU)
                  .has_value());
  EXPECT_EQ(libcArityForSymbol("IsProcessorFeaturePresent", LibCVariant::GNU)
                ->IntArgs,
            1);
}

TEST(LibCArity, VaListConsumersHaveFixedPrototypes) {
  auto VPrintf = libcArity("vprintf", LibCVariant::GNU);
  ASSERT_TRUE(VPrintf.has_value());
  EXPECT_EQ(VPrintf->IntArgs, 2);
  EXPECT_EQ(VPrintf->FpArgs, 0);

  // The va_list is one more pointer argument, after every fixed one.
  const std::pair<const char *, int> Consumers[] = {
      {"vfprintf", 3}, {"vsnprintf", 4}, {"vsprintf", 3}, {"vdprintf", 3},
      {"vscanf", 2},   {"vfscanf", 3},   {"vsscanf", 3},  {"vasprintf", 3}};
  for (const auto &[Name, IntArgs] : Consumers) {
    const auto Arity = libcArity(Name, LibCVariant::GNU);
    ASSERT_TRUE(Arity.has_value()) << Name;
    EXPECT_EQ(Arity->IntArgs, IntArgs) << Name;
  }
}

TEST(LibCArity, PosixRoutinesTakeTheirPrototypesArguments) {
  // Without a table entry the call-argument scan decides the count: gzip
  // printed fstat(fd, &st) with five arguments, and each PLT stub of these
  // routines printed its call with none.
  const std::pair<const char *, int> Expected[] = {
      {"fstat", 2},         {"stat", 2},        {"mmap", 6},
      {"sigaction", 3},     {"sigprocmask", 3}, {"setlocale", 2},
      {"readdir", 1},       {"strftime", 4},    {"getopt_long", 5},
      {"nl_langinfo", 1},   {"fnmatch", 3},     {"mbrtowc", 4},
      {"regexec", 5},       {"re_search", 6},   {"pthread_create", 4},
      {"socket", 3},        {"waitpid", 3},     {"reallocarray", 3},
      {"__assert_fail", 4}, {"__overflow", 2},  {"__uflow", 1},
      {"__fpending", 1},    {"mbrtoc32", 4},    {"fwrite_unlocked", 4}};
  for (const auto &[Name, IntArgs] : Expected) {
    const auto Arity = libcArityForSymbol(Name, LibCVariant::GNU);
    ASSERT_TRUE(Arity.has_value()) << Name;
    EXPECT_EQ(Arity->IntArgs, IntArgs) << Name;
    EXPECT_EQ(Arity->FpArgs, 0) << Name;
  }
}

TEST(LibCArity, UnistdExtensionsKeepTheirDeclaredIntegerArguments) {
  // An empty parameter list still fixes the argument count. A value
  // saved in another argument register across the call is not an input.
  const std::pair<const char *, std::string_view> Shapes[] = {
      {"getdtablesize", ""},
      {"group_member", "i"},
      {"setresuid", "iii"},
      {"setresgid", "iii"}};
  for (const auto &[Name, Shape] : Shapes) {
    SCOPED_TRACE(Name);
    EXPECT_STREQ(headerFor(Name), "unistd.h");
    EXPECT_EQ(libcReturnsValue(Name, LibCVariant::GNU), true);
    EXPECT_EQ(libcParameterShapes(Name, LibCVariant::GNU), Shape);
    for (unsigned Width : {4, 8}) {
      const auto Arity = libcArityForSymbol(Name, LibCVariant::GNU, Width);
      ASSERT_TRUE(Arity.has_value());
      EXPECT_EQ(Arity->IntArgs, Shape.size());
      EXPECT_EQ(Arity->FpArgs, 0u);
    }
  }
}

TEST(LibCArity, TerminalNamesAndEffectiveAccessUseTheirDeclaredCarriers) {
  constexpr auto GNU = LibCVariant::GNU;
  const std::pair<const char *, std::string_view> Shapes[] = {
      {"tcgetpgrp", "i"},   {"tcsetpgrp", "ii"}, {"ttyname", "i"},
      {"ttyname_r", "isl"}, {"eaccess", "si"},   {"euidaccess", "si"}};
  for (const auto &[Name, Shape] : Shapes) {
    SCOPED_TRACE(Name);
    EXPECT_STREQ(headerFor(Name), "unistd.h");
    EXPECT_EQ(libcParameterShapes(Name, GNU), Shape);
    for (unsigned Width : {4, 8}) {
      const auto Arity = libcArityForSymbol(Name, GNU, Width);
      ASSERT_TRUE(Arity);
      EXPECT_EQ(Arity->IntArgs, Shape.size());
      EXPECT_EQ(Arity->FpArgs, 0u);
    }
    for (unsigned I = 0; I < Shape.size(); ++I)
      EXPECT_EQ(isObjectPointerParameter(Name, I, GNU), Shape[I] == 's');
    EXPECT_EQ(libcResult(Name, GNU), std::string_view(Name) == "ttyname"
                                         ? LibCResult::Pointer
                                         : LibCResult::Value);
  }
  EXPECT_EQ(libcResultPointee("ttyname", GNU), LibCPointee::Characters);
  EXPECT_EQ(libcResultPointee("ttyname_r", GNU), LibCPointee::NoPointer);
}

TEST(LibCArity, NoArityWhereACountCannotSayIt) {
  // A variadic routine, an integer before a floating argument, an aggregate
  // result (a hidden pointer argument on i386) or an argument two 32-bit slots
  // wide keeps the call-argument scan's count.
  for (const char *Name : {"printf", "open", "fcntl", "jn", "div", "ldiv",
                           "lldiv", "imaxdiv", "ffsll", "imaxabs"})
    EXPECT_FALSE(libcArityForSymbol(Name, LibCVariant::GNU).has_value())
        << Name;
  // So does a routine the Windows C runtimes declare otherwise, since the
  // tables apply to every format by name: _mkdir(dir), Win64's
  // _setjmp(env, frame), msvcrt's wcstok(str, delim).
  for (const char *Name : {"mkdir", "setjmp", "_setjmp", "wcstok"})
    EXPECT_FALSE(libcArityForSymbol(Name, LibCVariant::GNU).has_value())
        << Name;
}

TEST(LibCArity, PreservesDarwinErrorSymbolSpelling) {
  auto DarwinError = libcArityForSymbol("___error", LibCVariant::GNU);
  ASSERT_TRUE(DarwinError.has_value());
  EXPECT_EQ(DarwinError->IntArgs, 0);
  EXPECT_EQ(DarwinError->FpArgs, 0);

  EXPECT_FALSE(libcArityForSymbol("error", LibCVariant::GNU).has_value());
  EXPECT_FALSE(libcArityForSymbol("__error", LibCVariant::GNU).has_value());
}

TEST(LibCArity, TranslationRoutines) {
  // sed's `_("unmatched `{'")` is dcgettext(NULL, msgid, LC_MESSAGES).  An
  // unbounded scan took two more live registers as arguments.
  const std::pair<const char *, int> Expected[] = {
      {"gettext", 1},     {"dgettext", 2},       {"dcgettext", 3},
      {"__dcgettext", 3}, {"ngettext", 3},       {"dngettext", 4},
      {"dcngettext", 5},  {"bindtextdomain", 2}, {"textdomain", 1}};
  for (const auto &[Name, IntArgs] : Expected) {
    const auto Arity = libcArityForSymbol(Name, LibCVariant::GNU);
    ASSERT_TRUE(Arity.has_value()) << Name;
    EXPECT_EQ(Arity->IntArgs, IntArgs) << Name;
    EXPECT_EQ(Arity->FpArgs, 0) << Name;
  }
  EXPECT_STREQ(headerFor("dcgettext"), "libintl.h");
}

namespace {
/// The row that says what the platform's declaration of a routine says.
template <class Result, class... Params>
LibCArity declaredArity(Result (*)(Params...)) {
  LibCArity Arity;
  Arity.IntArgs = (0 + ... + !std::is_floating_point_v<Params>);
  Arity.FpArgs = (0 + ... + std::is_floating_point_v<Params>);
  Arity.FpIsFloat = std::is_same_v<Result, float> ||
                    (false || ... || std::is_same_v<Params, float>);
  Arity.FpFirst = Arity.IntArgs && Arity.FpArgs;
  Arity.FpRet = !Arity.FpArgs;
  if constexpr (std::is_void_v<Result>)
    Arity.Result = LibCMathResult::Void;
  else if constexpr (std::is_same_v<Result, int>)
    Arity.Result = LibCMathResult::Int;
  else if constexpr (std::is_same_v<Result, long>)
    Arity.Result = LibCMathResult::Long;
  else if constexpr (std::is_same_v<Result, long long>)
    Arity.Result = LibCMathResult::LongLong;
  return Arity;
}

void expectSameArity(const LibCArity &Actual, const LibCArity &Expected) {
  EXPECT_EQ(Actual.IntArgs, Expected.IntArgs);
  EXPECT_EQ(Actual.FpArgs, Expected.FpArgs);
  EXPECT_EQ(Actual.FpIsFloat, Expected.FpIsFloat);
  EXPECT_EQ(Actual.FpFirst, Expected.FpFirst);
  EXPECT_EQ(Actual.FpRet, Expected.FpRet);
  EXPECT_EQ(Actual.FpRetLongDouble, Expected.FpRetLongDouble);
  EXPECT_EQ(Actual.FpRetComplex, Expected.FpRetComplex);
  EXPECT_EQ(Actual.Result, Expected.Result);
}
} // namespace

TEST(LibCArity, FloatMathIsWhatItsHeaderDeclares) {
  // C++ overloads the double forms; the float ones have one declaration.
#define ROUTINE(NAME)                                                          \
  {                                                                            \
    #NAME, declaredArity(&::NAME)                                              \
  }
  const std::pair<const char *, LibCArity> Declared[] = {
      ROUTINE(acosf),      ROUTINE(acoshf),       ROUTINE(asinf),
      ROUTINE(asinhf),     ROUTINE(atanf),        ROUTINE(atan2f),
      ROUTINE(atanhf),     ROUTINE(cbrtf),        ROUTINE(ceilf),
      ROUTINE(copysignf),  ROUTINE(cosf),         ROUTINE(coshf),
      ROUTINE(erff),       ROUTINE(erfcf),        ROUTINE(expf),
      ROUTINE(exp2f),      ROUTINE(expm1f),       ROUTINE(fabsf),
      ROUTINE(fdimf),      ROUTINE(floorf),       ROUTINE(fmaf),
      ROUTINE(fmaxf),      ROUTINE(fminf),        ROUTINE(fmodf),
      ROUTINE(frexpf),     ROUTINE(hypotf),       ROUTINE(ilogbf),
      ROUTINE(ldexpf),     ROUTINE(lgammaf),      ROUTINE(llrintf),
      ROUTINE(llroundf),   ROUTINE(log10f),       ROUTINE(log1pf),
      ROUTINE(log2f),      ROUTINE(logbf),        ROUTINE(logf),
      ROUTINE(lrintf),     ROUTINE(lroundf),      ROUTINE(modff),
      ROUTINE(nanf),       ROUTINE(nearbyintf),   ROUTINE(nextafterf),
      ROUTINE(powf),       ROUTINE(remainderf),   ROUTINE(remquof),
      ROUTINE(rintf),      ROUTINE(roundf),       ROUTINE(scalblnf),
      ROUTINE(scalbnf),    ROUTINE(sinf),         ROUTINE(sinhf),
      ROUTINE(sqrtf),      ROUTINE(tanf),         ROUTINE(tanhf),
      ROUTINE(tgammaf),    ROUTINE(truncf),
#ifdef __GLIBC__
      ROUTINE(exp10f),     ROUTINE(gammaf),       ROUTINE(j0f),
      ROUTINE(j1f),        ROUTINE(lgammaf_r),    ROUTINE(llogbf),
      ROUTINE(roundevenf), ROUTINE(significandf), ROUTINE(sincosf),
      ROUTINE(y0f),        ROUTINE(y1f),
#endif
  };
#undef ROUTINE
  for (const auto &[Name, Expected] : Declared) {
    SCOPED_TRACE(Name);
    for (const LibCVariant Variant :
         {LibCVariant::GNU, LibCVariant::Darwin, LibCVariant::Windows}) {
      const auto Arity = libcArityForSymbol(Name, Variant);
      ASSERT_TRUE(Arity.has_value());
      expectSameArity(*Arity, Expected);
    }
  }
}

TEST(LibCArity, FloatAndDoubleMathAreOneShape) {
  std::map<std::string_view, LibCArity> Rows;
  for (const LibCArityEntry &Row : kMathArity)
    EXPECT_TRUE(Rows.emplace(Row.Name, Row.Arity).second) << Row.Name;
  for (const auto &[Name, Arity] : Rows) {
    if (Arity.FpIsFloat)
      continue;
    // The reentrant forms put the `f` before `_r`; fpclassifyd is a double
    // form of its own name.
    std::string Float(Name);
    if (Name == "fpclassifyd")
      Float = "fpclassifyf";
    else if (Name.ends_with("_r"))
      Float.insert(Float.size() - 2, "f");
    else
      Float += 'f';
    SCOPED_TRACE(Float);
    const auto Partner = Rows.find(Float);
    ASSERT_NE(Partner, Rows.end());
    LibCArity Expected = Arity;
    Expected.FpIsFloat = true;
    expectSameArity(Partner->second, Expected);
  }
}

TEST(LibCArity, GNUThreadStorageUsesTheStartupTable) {
  for (Arch A : {Arch::MIPS32EL, Arch::MIPS64N32, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (const char *Name : {"__errno_location", "__ctype_b_loc",
                             "__ctype_tolower_loc", "__ctype_toupper_loc"}) {
      SCOPED_TRACE(Name);
      const auto Function = gnuImportPrototype(Name, LibCVariant::GNU, A);
      ASSERT_TRUE(Function);
      EXPECT_TRUE(Function->Params.empty());
      EXPECT_FALSE(Function->ReturnedParameter);
      ASSERT_TRUE(Function->ReturnType);
      EXPECT_EQ(Function->ReturnType->Kind, NdTypeKind::Ptr);
      EXPECT_EQ(Function->ReturnType->Size, isMIPSN64(A) ? 8 : 4);
      EXPECT_FALSE(gnuImportPrototype(Name, LibCVariant::Musl, A));
      EXPECT_FALSE(gnuImportPrototype(Name, LibCVariant::Bionic, A));
    }
    EXPECT_FALSE(gnuImportPrototype("__errno", LibCVariant::GNU, A));
    EXPECT_FALSE(gnuImportPrototype("__ctype_b", LibCVariant::GNU, A));
  }
}

TEST(LibCArity, ByteSearchCanReturnAnInteriorPointer) {
  for (uint16_t Width : {4, 8}) {
    SCOPED_TRACE(Width);
    for (const std::string_view Name :
         {"strchr", "strrchr", "strchrnul", "strstr", "strcasestr", "strpbrk",
          "memchr", "memrchr", "rawmemchr", "memmem"}) {
      SCOPED_TRACE(Name);
      const auto Find = gnuScalarPrototype(Name, LibCVariant::GNU, Width);
      ASSERT_TRUE(Find);
      EXPECT_FALSE(Find->ReturnedParameter);
      ASSERT_TRUE(Find->ReturnType);
      EXPECT_EQ(Find->ReturnType->Kind, NdTypeKind::Ptr);
      EXPECT_EQ(Find->ReturnType->Size, Width);
      const bool Strings =
          Name == "strstr" || Name == "strcasestr" || Name == "strpbrk";
      const bool Bounded = Name == "memchr" || Name == "memrchr";
      const bool Pair = Name == "memmem";
      ASSERT_EQ(Find->Params.size(), Pair ? 4u : Bounded ? 3u : 2u);
      for (unsigned I = 0; I != Find->Params.size(); ++I) {
        const bool Pointer = !I || Strings || (Pair && I == 2);
        const bool Character = I == 1 && !Strings && !Pair;
        const auto &T = Find->Params[I].second;
        ASSERT_TRUE(T);
        EXPECT_EQ(T->Kind, Pointer ? NdTypeKind::Ptr : NdTypeKind::Int);
        EXPECT_EQ(T->Size, Character ? 4 : Width);
        if (!Pointer)
          EXPECT_EQ(T->IsSigned, Character);
      }
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Musl, Width));
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Bionic, Width));
    }
    EXPECT_FALSE(gnuScalarPrototype("strchr_l", LibCVariant::GNU, Width));
    EXPECT_FALSE(gnuScalarPrototype("memccpy", LibCVariant::GNU, Width));
  }
}

TEST(LibCArity, MultibyteConversionsUseTheTargetSizeAndCharacterTypes) {
  for (Arch A : {Arch::MIPS32EL, Arch::MIPS64N32, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const unsigned Width = isMIPSN64(A) ? 8 : 4;
    for (const char *Name :
         {"mbrtowc", "mbrlen", "wcrtomb", "mbsrtowcs", "wcsrtombs", "mbstowcs",
          "wcstombs", "btowc", "mbtowc", "wctomb", "mbsinit", "wctob"}) {
      SCOPED_TRACE(Name);
      const auto F = gnuImportPrototype(Name, LibCVariant::GNU, A);
      ASSERT_TRUE(F);
      EXPECT_FALSE(gnuImportPrototype(Name, LibCVariant::Musl, A));
      EXPECT_FALSE(gnuImportPrototype(Name, LibCVariant::Bionic, A));
      const auto Arity = libcArityForSymbol(Name, LibCVariant::GNU, Width);
      ASSERT_TRUE(Arity);
      EXPECT_EQ(F->Params.size(), Arity->IntArgs);
      EXPECT_FALSE(F->IsVariadic);
      const std::string_view N = Name;
      const bool Integer =
          N == "mbtowc" || N == "wctomb" || N == "mbsinit" || N == "wctob";
      EXPECT_EQ(F->ReturnType->Kind, NdTypeKind::Int);
      EXPECT_EQ(F->ReturnType->Size, Integer || N == "btowc" ? 4 : Width);
      EXPECT_EQ(F->ReturnType->IsSigned, Integer);
      for (unsigned I = 0; I < F->Params.size(); ++I) {
        const auto &T = F->Params[I].second;
        if (N == "btowc" || N == "wctob" ||
            (I == 1 && (N == "wctomb" || N == "wcrtomb"))) {
          EXPECT_EQ(T->Kind, NdTypeKind::Int);
          EXPECT_EQ(T->Size, 4);
          EXPECT_EQ(T->IsSigned, N != "wctob");
        } else if (N != "wcrtomb" && I == (N == "mbrlen" ? 1u : 2u)) {
          EXPECT_EQ(T->Kind, NdTypeKind::Int);
          EXPECT_EQ(T->Size, Width);
          EXPECT_FALSE(T->IsSigned);
        } else {
          EXPECT_EQ(T->Kind, NdTypeKind::Ptr);
          EXPECT_EQ(T->Size, Width);
          if (I == 1 && (N == "mbsrtowcs" || N == "wcsrtombs")) {
            ASSERT_TRUE(T->Pointee);
            EXPECT_EQ(T->Pointee->Kind, NdTypeKind::Ptr);
            EXPECT_EQ(T->Pointee->Size, Width);
          }
        }
      }
    }
  }
}

TEST(LibCArity, GNUSignalOperationsTakeObjectPointersAndSignedInts) {
  for (uint16_t Width : {4, 8}) {
    SCOPED_TRACE(Width);
    for (const char *Name :
         {"sigemptyset", "sigfillset", "sigpending", "sigsuspend", "sigaddset",
          "sigdelset", "sigismember", "sigprocmask", "pthread_sigmask",
          "sigaction", "sigaltstack", "sigwait", "sigwaitinfo", "sigtimedwait",
          "kill", "killpg", "raise", "siginterrupt"}) {
      SCOPED_TRACE(Name);
      const auto F = gnuScalarPrototype(Name, LibCVariant::GNU, Width);
      ASSERT_TRUE(F);
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Musl, Width));
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Bionic, Width));
      const auto Arity = libcArityForSymbol(Name, LibCVariant::GNU, Width);
      ASSERT_TRUE(Arity);
      EXPECT_EQ(F->Params.size(), Arity->IntArgs);
      EXPECT_FALSE(F->IsVariadic);
      EXPECT_EQ(F->ReturnType->Kind, NdTypeKind::Int);
      EXPECT_EQ(F->ReturnType->Size, 4);
      EXPECT_TRUE(F->ReturnType->IsSigned);
      const auto Shape = libcParameterShapes(Name, LibCVariant::GNU);
      ASSERT_EQ(Shape.size(), F->Params.size());
      for (unsigned I = 0; I < Shape.size(); ++I) {
        const auto &T = F->Params[I].second;
        if (Shape[I] == 'p') {
          EXPECT_EQ(T->Kind, NdTypeKind::Ptr);
          EXPECT_EQ(T->Size, Width);
        } else {
          EXPECT_EQ(Shape[I], 'i');
          EXPECT_EQ(T->Kind, NdTypeKind::Int);
          EXPECT_EQ(T->Size, 4);
          EXPECT_TRUE(T->IsSigned);
        }
      }
    }
    // A function pointer or a union by value needs its own contract.
    EXPECT_FALSE(gnuScalarPrototype("signal", LibCVariant::GNU, Width));
    EXPECT_FALSE(gnuScalarPrototype("sigqueue", LibCVariant::GNU, Width));
  }
}

TEST(LibCArity, StreamCountsAndOffsetsUseDifferentSignedness) {
  for (uint16_t Bytes : {4, 8}) {
    SCOPED_TRACE(Bytes);
    for (const char *Name :
         {"fread", "fwrite", "fseek", "ftell", "feof", "ferror", "fflush",
          "fclose", "fgetc", "getc", "fputc", "putc", "puts", "fputs",
          "clearerr", "rewind", "close", "dup", "dup2"}) {
      SCOPED_TRACE(Name);
      const auto F = gnuScalarPrototype(Name, LibCVariant::GNU, Bytes);
      ASSERT_TRUE(F);
      const auto Arity = libcArityForSymbol(Name, LibCVariant::GNU, Bytes);
      ASSERT_TRUE(Arity);
      EXPECT_EQ(F->Params.size(), Arity->IntArgs);
      EXPECT_FALSE(F->IsVariadic);
      EXPECT_FALSE(F->ReturnedParameter);
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Musl, Bytes));
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Bionic, Bytes));
      if (F->Name == "clearerr" || F->Name == "rewind") {
        EXPECT_EQ(F->ReturnType->Kind, NdTypeKind::Void);
        ASSERT_EQ(F->Params.size(), 1u);
        EXPECT_EQ(F->Params.front().second->Kind, NdTypeKind::Ptr);
        continue;
      }
      const bool Transfer = F->Name == "fread" || F->Name == "fwrite";
      EXPECT_EQ(F->ReturnType->Kind, NdTypeKind::Int);
      EXPECT_EQ(F->ReturnType->IsSigned, !Transfer);
      EXPECT_EQ(F->ReturnType->Size,
                Transfer || F->Name == "ftell" ? Bytes : 4);
      if (Transfer) {
        ASSERT_EQ(F->Params.size(), 4u);
        EXPECT_EQ(F->Params.front().second->Kind, NdTypeKind::Ptr);
        EXPECT_EQ(F->Params.back().second->Kind, NdTypeKind::Ptr);
        for (unsigned I : {1, 2}) {
          const auto &Type = F->Params[I].second;
          EXPECT_EQ(Type->Kind, NdTypeKind::Int);
          EXPECT_EQ(Type->Size, Bytes);
          EXPECT_FALSE(Type->IsSigned);
        }
      } else if (F->Name == "fseek") {
        ASSERT_EQ(F->Params.size(), 3u);
        EXPECT_EQ(F->Params[1].second->Size, Bytes);
        EXPECT_TRUE(F->Params[1].second->IsSigned);
      }
    }
  }
}

TEST(LibCArity, GNUScalarWidthsFollowTheTargetDataModel) {
  for (uint16_t Bytes : {4, 8}) {
    SCOPED_TRACE(Bytes);
    const auto Prototype = [&](std::string_view Name) {
      return gnuScalarPrototype(Name, LibCVariant::GNU, Bytes);
    };
    const auto Length = Prototype("strlen");
    ASSERT_TRUE(Length);
    EXPECT_TRUE(Length->PrototypeFromCLibrary);
    EXPECT_EQ(Length->ReturnType->Kind, NdTypeKind::Int);
    EXPECT_FALSE(Length->ReturnType->IsSigned);
    EXPECT_EQ(Length->ReturnType->Size, Bytes);
    ASSERT_EQ(Length->Params.size(), 1u);
    EXPECT_EQ(Length->Params[0].second->Kind, NdTypeKind::Ptr);
    EXPECT_EQ(Length->Params[0].second->Size, Bytes);
    for (const char *Name :
         {"strcmp",    "strcasecmp", "fileno",      "free",
          "getpid",    "lseek",      "lseek64",     "strlen",
          "strnlen",   "strncmp",    "strncasecmp", "memcmp",
          "strtol",    "strtoul",    "strtoll",     "strtoull",
          "strtoimax", "strtoumax",  "mblen",       "__ctype_get_mb_cur_max",
          "sysconf",   "getppid",    "getpgrp",     "isatty",
          "read",      "write"}) {
      SCOPED_TRACE(Name);
      const auto Function = Prototype(Name);
      ASSERT_TRUE(Function);
      const auto Arity = libcArityForSymbol(Name, LibCVariant::GNU, Bytes);
      if (Bytes == 4 && Function->Name == "lseek64") {
        // Its three arguments cannot be counted as three ABI words.
        EXPECT_FALSE(Arity);
        EXPECT_EQ(Function->Params.size(), 3u);
      } else {
        ASSERT_TRUE(Arity);
        EXPECT_EQ(Function->Params.size(), Arity->IntArgs);
      }
      EXPECT_FALSE(Function->IsVariadic);
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Musl, Bytes));
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Bionic, Bytes));
      if (Function->Name == "free") {
        EXPECT_EQ(Function->ReturnType->Kind, NdTypeKind::Void);
        ASSERT_EQ(Function->Params.size(), 1u);
        EXPECT_EQ(Function->Params[0].second->Kind, NdTypeKind::Ptr);
        EXPECT_EQ(Function->Params[0].second->Size, Bytes);
      }
      if (Function->Name == "lseek" || Function->Name == "lseek64") {
        EXPECT_TRUE(Function->ReturnType->IsSigned);
        EXPECT_EQ(Function->ReturnType->Size,
                  Function->Name == "lseek64" ? 8 : Bytes);
        EXPECT_EQ(Function->Params[1].second->Size, Function->ReturnType->Size);
      }
      if (Function->Name.starts_with("strto")) {
        const bool Wide =
            Function->Name != "strtol" && Function->Name != "strtoul";
        EXPECT_EQ(Function->ReturnType->Size, Wide ? 8 : Bytes);
        EXPECT_EQ(Function->ReturnType->IsSigned,
                  !Function->Name.starts_with("strtou"));
        ASSERT_EQ(Function->Params.size(), 3u);
        EXPECT_EQ(Function->Params[0].second->Kind, NdTypeKind::Ptr);
        EXPECT_EQ(Function->Params[1].second->Kind, NdTypeKind::Ptr);
        EXPECT_EQ(Function->Params[2].second->Size, 4);
        EXPECT_TRUE(Function->Params[2].second->IsSigned);
      }
      if (Function->Name == "read" || Function->Name == "write" ||
          Function->Name == "sysconf") {
        EXPECT_EQ(Function->ReturnType->Size, Bytes);
        EXPECT_TRUE(Function->ReturnType->IsSigned);
      }
      if (Function->Name == "strnlen" ||
          Function->Name == "__ctype_get_mb_cur_max") {
        EXPECT_EQ(Function->ReturnType->Size, Bytes);
        EXPECT_FALSE(Function->ReturnType->IsSigned);
      }
      if (Function->Name == "strnlen" || Function->Name == "mblen" ||
          Function->Name == "memcmp" || Function->Name == "strncmp" ||
          Function->Name == "strncasecmp" || Function->Name == "read" ||
          Function->Name == "write") {
        ASSERT_FALSE(Function->Params.empty());
        EXPECT_EQ(Function->Params.back().second->Size, Bytes);
        EXPECT_FALSE(Function->Params.back().second->IsSigned);
      }
    }
    EXPECT_FALSE(Prototype("freeaddrinfo"));
    for (const std::string_view Name : {"malloc", "calloc", "realloc"}) {
      SCOPED_TRACE(Name);
      const auto Allocate = Prototype(Name);
      ASSERT_TRUE(Allocate);
      EXPECT_FALSE(Allocate->ReturnedParameter);
      EXPECT_EQ(Allocate->ReturnType->Kind, NdTypeKind::Ptr);
      EXPECT_EQ(Allocate->ReturnType->Size, Bytes);
      ASSERT_EQ(Allocate->Params.size(), Name == "malloc" ? 1u : 2u);
      for (unsigned I = 0; I < Allocate->Params.size(); ++I) {
        const auto &Type = Allocate->Params[I].second;
        const bool Old = Name == "realloc" && !I;
        EXPECT_EQ(Type->Kind, Old ? NdTypeKind::Ptr : NdTypeKind::Int);
        EXPECT_EQ(Type->Size, Bytes);
        if (!Old)
          EXPECT_FALSE(Type->IsSigned);
      }
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Musl, Bytes));
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Bionic, Bytes));
    }
    for (const char *Name : {"strcpy", "strncpy", "strcat", "strncat", "memcpy",
                             "memmove", "memset"}) {
      SCOPED_TRACE(Name);
      const auto Copy = Prototype(Name);
      ASSERT_TRUE(Copy);
      EXPECT_EQ(Copy->ReturnedParameter, 0u);
      EXPECT_EQ(Copy->ReturnType->Kind, NdTypeKind::Ptr);
      EXPECT_EQ(Copy->ReturnType->Size, Bytes);
      const bool Two = Copy->Name == "strcpy" || Copy->Name == "strcat";
      ASSERT_EQ(Copy->Params.size(), Two ? 2u : 3u);
      EXPECT_EQ(Copy->Params[0].second->Kind, NdTypeKind::Ptr);
      EXPECT_EQ(Copy->Params[0].second->Size, Bytes);
      const auto &Source = Copy->Params[1].second;
      const bool Fill = Copy->Name == "memset";
      EXPECT_EQ(Source->Kind, Fill ? NdTypeKind::Int : NdTypeKind::Ptr);
      EXPECT_EQ(Source->Size, Fill ? 4 : Bytes);
      if (!Two) {
        EXPECT_EQ(Copy->Params[2].second->Kind, NdTypeKind::Int);
        EXPECT_EQ(Copy->Params[2].second->Size, Bytes);
        EXPECT_FALSE(Copy->Params[2].second->IsSigned);
      }
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Musl, Bytes));
    }
    EXPECT_FALSE(Prototype("stpcpy"));
    for (const std::string_view Name :
         {"gettext", "dgettext", "dcgettext", "ngettext", "dngettext",
          "dcngettext"}) {
      SCOPED_TRACE(Name);
      const auto Message = Prototype(Name);
      ASSERT_TRUE(Message);
      EXPECT_FALSE(Message->ReturnedParameter);
      EXPECT_EQ(Message->ReturnType->Kind, NdTypeKind::Ptr);
      EXPECT_EQ(Message->ReturnType->Size, Bytes);
      const bool Category = Name.starts_with("dc");
      const bool Plural = Name.find('n') != std::string_view::npos;
      const unsigned Strings = 1 + Name.starts_with("d") + Plural;
      ASSERT_EQ(Message->Params.size(), Strings + Plural + Category);
      for (unsigned I = 0; I < Strings; ++I) {
        EXPECT_EQ(Message->Params[I].second->Kind, NdTypeKind::Ptr);
        EXPECT_EQ(Message->Params[I].second->Size, Bytes);
      }
      if (Plural) {
        const auto &Count = Message->Params[Strings].second;
        EXPECT_EQ(Count->Kind, NdTypeKind::Int);
        EXPECT_EQ(Count->Size, Bytes);
        EXPECT_FALSE(Count->IsSigned);
      }
      if (Category) {
        const auto &Index = Message->Params.back().second;
        EXPECT_EQ(Index->Kind, NdTypeKind::Int);
        EXPECT_EQ(Index->Size, 4u);
        EXPECT_TRUE(Index->IsSigned);
      }
      EXPECT_FALSE(gnuScalarPrototype(Name, LibCVariant::Musl, Bytes));
    }
    const auto Alias = Prototype("__dcgettext");
    ASSERT_TRUE(Alias);
    ASSERT_EQ(Alias->Params.size(), 3u);
    EXPECT_EQ(Alias->Params[1].second->Kind, NdTypeKind::Ptr);
    EXPECT_EQ(Alias->Params[2].second->Size, 4u);
    EXPECT_FALSE(Prototype("gettext_local"));
    EXPECT_FALSE(Prototype("textdomain"));
    EXPECT_FALSE(Prototype("__strcpy_chk"));
    EXPECT_FALSE(Prototype("strlen_helper"));
    EXPECT_FALSE(Prototype("strtol_l"));
    EXPECT_FALSE(Prototype("strtoul_alias"));
    EXPECT_FALSE(Prototype("__strlen_chk"));
  }
  EXPECT_FALSE(gnuScalarPrototype("strlen", LibCVariant::GNU, 0));
}

TEST(LibCArity, MathResultsFollowThePlatformsIntegerWidths) {
  const auto Prototype = [](const char *Name, LibCVariant Variant,
                            uint16_t PointerBytes) {
    return arityFloatPrototype(Name, Variant, PointerBytes);
  };
  struct Platform {
    LibCVariant Variant;
    uint16_t PointerBytes;
    uint16_t LongBytes;
  };
  for (const auto &[Variant, PointerBytes, LongBytes] :
       {Platform{LibCVariant::GNU, 8, 8}, Platform{LibCVariant::GNU, 4, 4},
        Platform{LibCVariant::Darwin, 8, 8},
        Platform{LibCVariant::Windows, 8, 4},
        Platform{LibCVariant::Windows, 4, 4}}) {
    SCOPED_TRACE(static_cast<int>(Variant));
    SCOPED_TRACE(PointerBytes);
    const std::pair<const char *, uint16_t> Integers[] = {
        {"isnan", 4},           {"ilogbf", 4}, {"lrint", LongBytes},
        {"lroundf", LongBytes}, {"llrint", 8}, {"llroundf", 8}};
    for (const auto &[Name, Bytes] : Integers) {
      SCOPED_TRACE(Name);
      const auto Function = Prototype(Name, Variant, PointerBytes);
      ASSERT_TRUE(Function.has_value());
      ASSERT_TRUE(Function->ReturnType);
      EXPECT_EQ(Function->ReturnType->Kind, NdTypeKind::Int);
      EXPECT_EQ(Function->ReturnType->Size, Bytes);
      ASSERT_EQ(Function->Params.size(), 1u);
      EXPECT_EQ(Function->Params[0].second->Kind, NdTypeKind::Float);
      EXPECT_EQ(Function->Params[0].second->Size,
                std::string_view(Name).ends_with("f") ? 4 : 8);
    }
    // Where an int, a long and a pointer are words alike, the arguments after
    // the floating one are such words; elsewhere the count cannot say which.
    const auto Ldexp = Prototype("ldexp", Variant, PointerBytes);
    const auto Sincos = Prototype("sincosf", Variant, PointerBytes);
    EXPECT_EQ(Ldexp.has_value(), PointerBytes == 4);
    EXPECT_EQ(Sincos.has_value(), PointerBytes == 4);
    if (!Ldexp || !Sincos)
      continue;
    EXPECT_EQ(Ldexp->ReturnType->Kind, NdTypeKind::Float);
    EXPECT_EQ(Ldexp->ReturnType->Size, 8);
    ASSERT_EQ(Ldexp->Params.size(), 2u);
    EXPECT_EQ(Ldexp->Params[0].second->Size, 8);
    EXPECT_EQ(Ldexp->Params[1].second->Kind, NdTypeKind::Int);
    EXPECT_EQ(Sincos->ReturnType->Kind, NdTypeKind::Void);
    ASSERT_EQ(Sincos->Params.size(), 3u);
    EXPECT_EQ(Sincos->Params[0].second->Size, 4);
  }
  // No floating argument, or none in an order the tables give.
  for (const char *Name : {"nan", "strtod", "jn", "strlen"})
    EXPECT_FALSE(Prototype(Name, LibCVariant::GNU, 4).has_value()) << Name;
}

TEST(LibCArity, FiniteMathNamesAreTheRoutinesTheyReplace) {
  // glibc 2.15 to 2.30 gave -ffast-math programs entry points that leave
  // errno alone.
  EXPECT_EQ(routineOfSymbol("__exp_finite", LibCVariant::GNU), "exp");
  EXPECT_EQ(routineOfSymbol("__powf_finite", LibCVariant::GNU), "powf");
  EXPECT_EQ(routineOfSymbol("__lgamma_r_finite", LibCVariant::GNU), "lgamma_r");
  // `finite` itself is a routine, and MSVC's `_finite` too.
  EXPECT_EQ(routineOfSymbol("__finite", LibCVariant::GNU), "__finite");
  EXPECT_EQ(routineOfSymbol("exp_finite", LibCVariant::GNU), "exp_finite");
  EXPECT_EQ(routineOfSymbol("_finite", LibCVariant::Windows), "_finite");
  EXPECT_EQ(routineOfSymbol("__exp_finite", LibCVariant::Windows),
            "__exp_finite");
  const auto Exp = libcArityForSymbol("__exp_finite", LibCVariant::GNU);
  ASSERT_TRUE(Exp.has_value());
  EXPECT_EQ(floatReturnBytes(*Exp), 8);
}

// =====================================================================
// isKnownFunction
// =====================================================================

TEST(IsKnownFunction, BasicLibCFunctions) {
  EXPECT_TRUE(isKnownFunction("printf"));
  EXPECT_TRUE(isKnownFunction("strlen"));
  EXPECT_TRUE(isKnownFunction("malloc"));
  EXPECT_TRUE(isKnownFunction("free"));
  EXPECT_TRUE(isKnownFunction("memcpy"));
}

TEST(IsKnownFunction, NotLibC) {
  EXPECT_FALSE(isKnownFunction("my_custom_func"));
  EXPECT_FALSE(isKnownFunction(""));
  EXPECT_FALSE(isKnownFunction("printk"));
  EXPECT_FALSE(isKnownFunction("NSLog"));
}

// =====================================================================
// headerFor
// =====================================================================

TEST(HeaderFor, GnuAndPosixHeadersOfTheArityTables) {
  EXPECT_STREQ(headerFor("getopt_long"), "getopt.h");
  EXPECT_STREQ(headerFor("nl_langinfo"), "langinfo.h");
  EXPECT_STREQ(headerFor("fnmatch"), "fnmatch.h");
  EXPECT_STREQ(headerFor("__fpending"), "stdio_ext.h");
  EXPECT_STREQ(headerFor("mbrtoc32"), "uchar.h");
  EXPECT_STREQ(headerFor("renameat"), "stdio.h");
  EXPECT_STREQ(headerFor("futimens"), "sys/stat.h");
  EXPECT_STREQ(headerFor("re_search"), "regex.h");
}

TEST(HeaderFor, SemaphoreRoutines) {
  // A unit that takes bionic's typedef-named sem_t from <semaphore.h>
  // includes the header, which declares these routines: one the unit
  // declared `extern int sem_open();` beside it did not compile.
  for (const char *Name :
       {"sem_close", "sem_destroy", "sem_getvalue", "sem_init", "sem_open",
        "sem_post", "sem_timedwait", "sem_trywait", "sem_unlink", "sem_wait"})
    EXPECT_STREQ(headerFor(Name), "semaphore.h") << Name;
  EXPECT_EQ(varArgFixedCount("sem_open", LibCVariant::Bionic), 2u);
  // Its name is a pointer C does not convert an integer to, and its result
  // a pointer, which an integer local takes converted.
  EXPECT_TRUE(isObjectPointerParameter("sem_open", 0, LibCVariant::Bionic));
  EXPECT_TRUE(isCStringParameter("sem_open", 0));
  EXPECT_EQ(libcReturnsValue("sem_open", LibCVariant::Bionic), true);
  const auto Init = libcArityForSymbol("sem_init", LibCVariant::Bionic);
  ASSERT_TRUE(Init.has_value());
  EXPECT_EQ(Init->IntArgs, 3);
}

TEST(HeaderFor, DataObjectsTheirHeadersDeclare) {
  // The image's copy of a header's object is the header's, of the type the
  // header declares it with.
  EXPECT_STREQ(headerOfDataObject("stdin"), "stdio.h");
  EXPECT_STREQ(typeOfDataObject("stdin"), "FILE *");
  EXPECT_STREQ(typeOfDataObject("optind"), "int");
  EXPECT_STREQ(typeOfDataObject("timezone"), "long");
  EXPECT_EQ(typeOfDataObject("my_stream"), nullptr);
  // gawk defines its own regex's re_syntax_options, which <regex.h>
  // declares as a reg_syntax_t: an int64_t of its own did not compile.
  EXPECT_STREQ(headerOfDataObject("re_syntax_options"), "regex.h");
  EXPECT_STREQ(typeOfDataObject("re_syntax_options"), "reg_syntax_t");
  // The GNU objects 398 Debian programs copy (program_invocation_short_name)
  // and 187 reach (__environ), which <errno.h> and <unistd.h> declare under
  // _GNU_SOURCE, as the units define it.
  EXPECT_STREQ(headerOfDataObject("environ"), "unistd.h");
  EXPECT_STREQ(typeOfDataObject("__environ"), "char **");
  EXPECT_STREQ(headerOfDataObject("program_invocation_short_name"), "errno.h");
  EXPECT_STREQ(typeOfDataObject("program_invocation_name"), "char *");
}

TEST(HeaderFor, DarwinsPrivateStatEntryAndThreadHandle) {
  EXPECT_STREQ(headerFor("fstatat64", BinaryFormat::ELF), "sys/stat.h");
  EXPECT_EQ(headerFor("fstatat64", BinaryFormat::MachO), nullptr);
  const auto *Prototype = libcPrototype("fstatat64", BinaryFormat::MachO);
  ASSERT_NE(Prototype, nullptr);
  EXPECT_EQ(Prototype->ParamCount, 4U);
  EXPECT_EQ(Prototype->Params[2], "void *");
  EXPECT_TRUE(isObjectPointerParameter("pthread_kill", 0, LibCVariant::Darwin));
  EXPECT_FALSE(isObjectPointerParameter("pthread_kill", 0, LibCVariant::GNU));
}

TEST(HeaderFor, RoutinesTheGnuLibrarysMacrosCall) {
  // The GNU C Library's headers declare the routines their macros and
  // inline functions call, which programs import by these names: getline's
  // __getdelim, SIGRTMIN's __libc_current_sigrtmin, sigsetjmp's
  // __sigsetjmp, CPU_COUNT's __sched_cpucount, gettext's __dcgettext and
  // mbrlen's __mbrlen.  A unit that includes the header takes their
  // declarations and declares none of its own beside them.
  EXPECT_STREQ(headerFor("__getdelim"), "stdio.h");
  EXPECT_STREQ(headerFor("__libc_current_sigrtmin"), "signal.h");
  EXPECT_STREQ(headerFor("__libc_current_sigrtmax"), "signal.h");
  EXPECT_STREQ(headerFor("__sigsetjmp"), "setjmp.h");
  EXPECT_STREQ(headerFor("__sched_cpucount"), "sched.h");
  EXPECT_STREQ(headerFor("__dcgettext"), "libintl.h");
  EXPECT_STREQ(headerFor("__mbrlen"), "wchar.h");
  const auto Getdelim = libcArity("__getdelim", LibCVariant::GNU);
  ASSERT_TRUE(Getdelim.has_value());
  EXPECT_EQ(Getdelim->IntArgs, 4);
  EXPECT_TRUE(isObjectPointerParameter("__getdelim", 3, LibCVariant::GNU));
  EXPECT_FALSE(isObjectPointerParameter("__getdelim", 2, LibCVariant::GNU));
  EXPECT_EQ(libcResult("__sched_cpualloc", LibCVariant::GNU),
            LibCResult::Pointer);
}

TEST(HeaderFor, UnderscoredRoutinesTakeTheirObjectPointers) {
  // A row names a routine as its header declares it, and the lookups ignore
  // leading underscores on both sides: __fwriting's and __fpending's
  // streams and __assert_fail's strings are pointers C converts no integer
  // to, as __memcpy's are memcpy's.  The rows never matched before.
  EXPECT_TRUE(isObjectPointerParameter("__fwriting", 0, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("__fpending", 0, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("__overflow", 0, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("__assert_fail", 1, LibCVariant::GNU));
  EXPECT_FALSE(isObjectPointerParameter("__assert_fail", 2, LibCVariant::GNU));
}

TEST(HeaderFor, LargeFileRoutinesAreTheirRoutines) {
  // The GNU C Library's large-file names, which 197 Debian programs import
  // as open64 and 185 as fopen64, are declared by their routines' headers
  // and take and return what the routines do.  Their arity is their own: an
  // off64_t takes two slots of a 32-bit target's stack.
  EXPECT_STREQ(headerFor("open64"), "fcntl.h");
  EXPECT_STREQ(headerFor("fopen64"), "stdio.h");
  EXPECT_TRUE(isKnownFunction("stat64"));
  EXPECT_EQ(largeFileRoutine("readdir64"), "readdir");
  EXPECT_EQ(largeFileRoutine("read"), "");
  EXPECT_TRUE(isObjectPointerParameter("fopen64", 0, LibCVariant::GNU));
  EXPECT_TRUE(isCStringParameter("open64", 0));
  // The strings a routine takes, all at once: the large-file routine's are
  // its routine's, and a routine with none has none.
  EXPECT_EQ(cStringParameters("open64"), 1u);
  EXPECT_EQ(cStringParameters("fopen64"), 3u);
  EXPECT_EQ(cStringParameters("__strlen"), 1u);
  EXPECT_EQ(cStringParameters("strcmp"), 3u);
  EXPECT_EQ(cStringParameters("memcpy"), 0u);
  for (const char *Name : {"fopen", "strlen", "strcmp", "sem_open", "read"})
    for (unsigned Index = 0; Index < 8; ++Index)
      EXPECT_EQ((cStringParameters(Name) >> Index) & 1,
                isCStringParameter(Name, Index) ? 1u : 0u)
          << Name << " " << Index;
  // What the machine passes for each parameter, a letter each, of a routine
  // of the GNU library: the first and the last row of the table, one whose
  // header declares it with underscores, and a large-file routine by its
  // routine's row.
  EXPECT_EQ(libcParameterShapes("dup2", LibCVariant::GNU), "ii");
  EXPECT_EQ(libcParameterShapes("memcpy", LibCVariant::GNU), "vvl");
  EXPECT_EQ(libcParameterShapes("fgets", LibCVariant::GNU), "sip");
  EXPECT_EQ(libcParameterShapes("ldexp", LibCVariant::GNU), "Fi");
  EXPECT_EQ(libcParameterShapes("vprintf", LibCVariant::GNU), "s?");
  EXPECT_EQ(libcParameterShapes("__assert_fail", LibCVariant::GNU), "ssis");
  EXPECT_EQ(libcParameterShapes("open64", LibCVariant::GNU),
            libcParameterShapes("open", LibCVariant::GNU));
  EXPECT_FALSE(libcParameterShapes("open", LibCVariant::GNU).empty());
  EXPECT_EQ(libcParameterShapes("no_such_routine", LibCVariant::GNU), "");
  // Read from the GNU library's headers, they answer for no other.
  EXPECT_EQ(libcParameterShapes("dup2", LibCVariant::Musl), "");
  EXPECT_EQ(varArgFixedCount("open64", LibCVariant::GNU), 2u);
  EXPECT_EQ(libcResult("fopen64", LibCVariant::GNU), LibCResult::Pointer);
  EXPECT_FALSE(libcArity("pread64", LibCVariant::GNU).has_value());
  // One that passes its routine's arguments slot for slot takes the routine's
  // count of them: a call to fstat64 reads no vector register the caller
  // zeroed to clear the record it passes.
  EXPECT_EQ(largeFileArgumentsRoutine("fstat64"), "fstat");
  EXPECT_EQ(largeFileArgumentsRoutine("pread64"), "");
  EXPECT_EQ(largeFileArgumentsRoutine("ftello64"), "");
  EXPECT_TRUE(returnsLargeFileOffset("ftello64"));
  EXPECT_TRUE(returnsLargeFileOffset("lseek64"));
  EXPECT_FALSE(returnsLargeFileOffset("ftello"));
  EXPECT_FALSE(returnsLargeFileOffset("fseeko64"));
  EXPECT_FALSE(returnsLargeFileOffset("ftello64_extra"));
  // Where a word holds a 64-bit integer, an off64_t fills one as an off_t
  // does: mmap64 takes mmap's six arguments on a 64-bit target, not the
  // eight argument registers an AArch64 caller happens to have set. A 32-bit
  // target's, or an unknown one's, stays unknown.
  EXPECT_EQ(largeFileArgumentsRoutine("pread64", 8), "pread");
  EXPECT_EQ(largeFileArgumentsRoutine("pread64", 4), "");
  EXPECT_EQ(libcArity("mmap64", LibCVariant::GNU, 8)->IntArgs, 6);
  EXPECT_FALSE(libcArity("mmap64", LibCVariant::GNU, 4).has_value());
  EXPECT_EQ(libcArityForSymbol("lseek64", LibCVariant::GNU, 8)->IntArgs, 3);
  ASSERT_TRUE(libcArity("fstat64", LibCVariant::GNU).has_value());
  EXPECT_EQ(libcArity("fstat64", LibCVariant::GNU)->IntArgs, 2);
  EXPECT_EQ(libcArity("stat64", LibCVariant::GNU)->FpArgs, 0);
  EXPECT_EQ(libcArity("readdir64", LibCVariant::GNU)->IntArgs, 1);
  EXPECT_EQ(libcArityForSymbol("_fstat64", LibCVariant::Darwin)->IntArgs, 2);
  // A function it takes names the large-file record, not the routine's.
  EXPECT_EQ(
      functionPointerParameter("scandir64", 2, LibCVariant::GNU).value_or(""),
      "int (*)(const struct dirent64 *)");
  EXPECT_EQ(
      functionPointerParameter("scandir", 2, LibCVariant::GNU).value_or(""),
      "int (*)(const struct dirent *)");
}

TEST(HeaderFor, HeadersDeclareWhatProgramsImportFromThem) {
  // Rust's standard library imports pause and, weakly, statx. A unit that
  // includes unistd.h and sys/stat.h for other routines takes their
  // declarations there: one of its own, returning a machine word, conflicts
  // with the header's.
  EXPECT_STREQ(headerFor("pause"), "unistd.h");
  EXPECT_STREQ(headerFor("statx"), "sys/stat.h");
  EXPECT_EQ(libcArity("pause", LibCVariant::GNU)->IntArgs, 0);
  EXPECT_EQ(libcArity("statx", LibCVariant::GNU)->IntArgs, 5);
  EXPECT_EQ(libcResult("statx", LibCVariant::GNU), LibCResult::Value);
  EXPECT_TRUE(isObjectPointerParameter("statx", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("statx", 4, LibCVariant::GNU));
  // Go's darwin runtime calls pthread_kill through libSystem: signal.h
  // declares it, so the image's stub of the name steps aside from it.
  EXPECT_STREQ(headerFor("pthread_kill"), "signal.h");
  EXPECT_EQ(libcArity("pthread_kill", LibCVariant::Darwin)->IntArgs, 2);
}

TEST(HeaderFor, PasswordAndGroupDatabases) {
  // A program that reads a user's entry calls getpwnam, which <pwd.h>
  // declares with a const parameter: the unit takes that declaration, where
  // one of its own from the type library, which keeps no const, contradicts
  // it once a record definition includes the header.
  EXPECT_STREQ(headerFor("getpwnam"), "pwd.h");
  EXPECT_STREQ(headerFor("getgrgid_r"), "grp.h");
  EXPECT_STREQ(headerFor("getspnam"), "shadow.h");
  EXPECT_EQ(libcArity("getpwnam_r", LibCVariant::GNU)->IntArgs, 5);
  EXPECT_EQ(libcArity("endgrent", LibCVariant::GNU)->IntArgs, 0);
  EXPECT_TRUE(isObjectPointerParameter("getpwnam", 0, LibCVariant::GNU));
  EXPECT_EQ(libcResult("getpwuid", LibCVariant::GNU), LibCResult::Pointer);
  // Darwin's <unistd.h> declares initgroups, which glibc's <grp.h> does.
  EXPECT_EQ(headerFor("initgroups"), nullptr);
}

TEST(HeaderFor, StdioFunctions) {
  EXPECT_STREQ(headerFor("printf"), "stdio.h");
  EXPECT_STREQ(headerFor("fprintf"), "stdio.h");
  EXPECT_STREQ(headerFor("snprintf"), "stdio.h");
}

TEST(HeaderFor, PosixAndBsdRoutinesTheArityTablesName) {
  // Absent from the header lists, each was declared `extern int` and lost
  // its result: popen's FILE *, random's long, drand48's double.
  for (const char *Name :
       {"ctermid", "fmemopen", "getdelim", "getline", "getw", "open_memstream",
        "pclose", "popen", "putw", "tempnam"})
    EXPECT_STREQ(headerFor(Name), "stdio.h") << Name;
  for (const char *Name :
       {"arc4random", "drand48", "erand48", "getprogname", "initstate",
        "jrand48", "lrand48", "mkdtemp", "mrand48", "nrand48", "random",
        "reallocf", "seed48", "setprogname", "setstate", "srand48", "srandom"})
    EXPECT_STREQ(headerFor(Name), "stdlib.h") << Name;
}

TEST(HeaderFor, UnknownReturnsNull) {
  EXPECT_EQ(headerFor("not_a_real_function"), nullptr);
  EXPECT_EQ(headerFor(""), nullptr);
}

// =====================================================================
// LibCPrototype — routines no standard header declares
// =====================================================================

namespace {
template <size_t N>
void expectWellFormed(const std::array<LibCPrototype, N> &Prototypes) {
  for (const LibCPrototype &Prototype : Prototypes) {
    SCOPED_TRACE(std::string(Prototype.Name));
    EXPECT_FALSE(Prototype.Name.empty());
    EXPECT_FALSE(Prototype.Return.empty());
    for (size_t I = 0; I < Prototype.Params.size(); ++I)
      EXPECT_EQ(Prototype.Params[I].empty(), I >= Prototype.ParamCount);
    // A header declaring the routine would conflict with the prototype.
    EXPECT_FALSE(isKnownFunction(Prototype.Name));
    EXPECT_FALSE(isKnownFunction(stripLeadingUnderscores(Prototype.Name)));
    EXPECT_EQ(libcPrototype(Prototype.Name, BinaryFormat::COFF), &Prototype);
    // The vararg traits read the same fixed parameters.
    const auto Variant = Prototype.Format == BinaryFormat::COFF
                             ? LibCVariant::Windows
                             : LibCVariant::GNU;
    EXPECT_EQ(varArgFixedCount(Prototype.Name, Variant),
              Prototype.Variadic ? Prototype.ParamCount : 0u);
  }
}

/// A table whose arities the registry derives.
template <size_t N>
void expectDerivedArity(const std::array<LibCPrototype, N> &Prototypes) {
  for (const LibCPrototype &Prototype : Prototypes) {
    SCOPED_TRACE(std::string(Prototype.Name));
    const auto Arity = libcArityForSymbol(Prototype.Name, LibCVariant::GNU);
    if (Prototype.Variadic) {
      EXPECT_FALSE(Arity.has_value());
      continue;
    }
    ASSERT_TRUE(Arity.has_value());
    EXPECT_EQ(Arity->IntArgs, Prototype.ParamCount);
    EXPECT_EQ(Arity->FpArgs, 0);
    EXPECT_EQ(libcPrototype(Prototype.Name, BinaryFormat::ELF), &Prototype);
  }
}
} // namespace

TEST(LibCPrototype, TablesAreWellFormed) {
  expectWellFormed(kStartupPrototypes);
  expectWellFormed(kItaniumRuntimePrototypes);
  expectWellFormed(kFortifyPrototypes);
  expectWellFormed(kWindowsCRTPrototypes);
}

TEST(LibCPrototype, ArityDerivesFromThePortablePrototypes) {
  expectDerivedArity(kStartupPrototypes);
  expectDerivedArity(kItaniumRuntimePrototypes);
  expectDerivedArity(kFortifyPrototypes);
  // The arities the exception runtime table gave before.
  EXPECT_EQ(libcArity("cxa_throw", LibCVariant::GNU)->IntArgs, 3);
  EXPECT_EQ(libcArity("cxa_begin_catch", LibCVariant::GNU)->IntArgs, 1);
  EXPECT_EQ(libcArity("Unwind_ForcedUnwind", LibCVariant::GNU)->IntArgs, 3);
  EXPECT_EQ(libcArity("libc_start_main", LibCVariant::GNU)->IntArgs, 7);
}

TEST(LibCPrototype, WindowsRuntimeNamesStayInPE) {
  for (const LibCPrototype &Prototype : kWindowsCRTPrototypes) {
    SCOPED_TRACE(std::string(Prototype.Name));
    EXPECT_EQ(libcPrototype(Prototype.Name, BinaryFormat::ELF), nullptr);
    EXPECT_EQ(libcPrototype(Prototype.Name, BinaryFormat::MachO), nullptr);
    // Without underscores _lock is any other runtime's lock: only the
    // Windows API routines the exception tables already name have a
    // portable arity, and it is theirs.
    if (const auto Arity = libcArityForSymbol(Prototype.Name, LibCVariant::GNU))
      EXPECT_EQ(Arity->IntArgs, Prototype.ParamCount);
  }
  EXPECT_FALSE(libcArityForSymbol("_lock", LibCVariant::GNU).has_value());
  EXPECT_FALSE(libcArityForSymbol("terminate", LibCVariant::GNU).has_value());
}

TEST(LibCPrototype, NativeByteRoutinesKeepTheirABIWithoutWindowsHeaders) {
  for (auto Name : {"RtlMoveMemory", "RtlZeroMemory"}) {
    const auto *Prototype = libcPrototype(Name, BinaryFormat::COFF);
    ASSERT_NE(Prototype, nullptr);
    EXPECT_TRUE(Prototype->Winapi);
    EXPECT_FALSE(Prototype->Variadic);
    EXPECT_EQ(Prototype->Return, "void");
    EXPECT_EQ(Prototype->Params[0], "void *");
    if (Prototype->Name == "RtlMoveMemory") {
      ASSERT_EQ(Prototype->ParamCount, 3u);
      EXPECT_EQ(Prototype->Params[1], "const void *");
    } else {
      ASSERT_EQ(Prototype->ParamCount, 2u);
    }
    EXPECT_EQ(Prototype->Params[Prototype->ParamCount - 1], "size_t");
    EXPECT_EQ(i386WinapiStackBytes(*Prototype), Prototype->ParamCount * 4u);
    EXPECT_EQ(libcResult(Name, LibCVariant::Windows), LibCResult::Void);
    EXPECT_FALSE(libcPrototype(Name, BinaryFormat::ELF));
  }
}

TEST(LibCPrototype, WindowsSecurityCookieStartupTakesNoEntryRegisters) {
  const auto *Prototype =
      libcPrototype("__security_init_cookie", BinaryFormat::COFF);
  ASSERT_NE(Prototype, nullptr);
  EXPECT_EQ(Prototype->ParamCount, 0u);
  EXPECT_FALSE(Prototype->Variadic);
  EXPECT_FALSE(Prototype->Winapi);
  EXPECT_EQ(libcResult("__security_init_cookie", LibCVariant::Windows),
            LibCResult::Void);
  EXPECT_FALSE(libcPrototype("security_init_cookie", BinaryFormat::COFF));
}

TEST(LibCPrototype, WindowsLongJumpHasTwoParametersAndNoResult) {
  const auto *Prototype = libcPrototype("_longjmpex", BinaryFormat::COFF);
  ASSERT_NE(Prototype, nullptr);
  EXPECT_EQ(Prototype->Return, "void");
  EXPECT_EQ(Prototype->ParamCount, 2u);
  EXPECT_EQ(Prototype->Params[0], "int *");
  EXPECT_EQ(Prototype->Params[1], "int");
  EXPECT_FALSE(Prototype->Variadic);
  EXPECT_FALSE(Prototype->Winapi);
  EXPECT_EQ(libcResult("_longjmpex", LibCVariant::Windows), LibCResult::Void);
  EXPECT_EQ(libcPrototype("_longjmpex", BinaryFormat::ELF), nullptr);
  EXPECT_EQ(libcPrototype("_longjmpex", BinaryFormat::MachO), nullptr);
}

TEST(LibCPrototype, WindowsExceptionRuntimePopsThePointersItReceives) {
  const struct {
    const char *Name;
    unsigned Pointers;
    bool NoReturn;
  } Cases[] = {{"_seh_longjmp_unwind", 1, false},
               {"_seh_longjmp_unwind4", 1, false},
               {"__CxxLongjmpUnwind", 1, false},
               {"_CxxThrowException", 2, true}};
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Name);
    const auto *Prototype = libcPrototype(C.Name, BinaryFormat::COFF);
    ASSERT_NE(Prototype, nullptr);
    ASSERT_EQ(Prototype->ParamCount, C.Pointers);
    for (unsigned I = 0; I < C.Pointers; ++I)
      EXPECT_EQ(Prototype->Params[I], "void *");
    EXPECT_EQ(i386WinapiStackBytes(*Prototype), C.Pointers * 4);
    EXPECT_EQ(libcResult(C.Name, LibCVariant::Windows), LibCResult::Void);
    EXPECT_EQ(isNoReturnFunction(C.Name), C.NoReturn);
    EXPECT_FALSE(libcPrototype(C.Name, BinaryFormat::ELF));
    EXPECT_FALSE(libcPrototype(C.Name + 1, BinaryFormat::COFF));
  }
}

TEST(LibCPrototype, WindowsCRTHandlerAndLocaleKeepPointerContracts) {
  const auto *Handler =
      libcPrototype("_set_invalid_parameter_handler", BinaryFormat::COFF);
  ASSERT_NE(Handler, nullptr);
  EXPECT_EQ(Handler->ParamCount, 1u);
  EXPECT_EQ(libcResult(Handler->Name, LibCVariant::Windows),
            LibCResult::Pointer);
  EXPECT_TRUE(isPointerType(Handler->Params[0]));
  // The format-qualified prototype owns this callback contract. It must
  // not enter the portable registry after stripping its leading underscore.
  EXPECT_FALSE(libcArityForSymbol(Handler->Name, LibCVariant::GNU));
  EXPECT_EQ(libcPrototype(Handler->Name, BinaryFormat::ELF), nullptr);
  EXPECT_EQ(libcPrototype(Handler->Name, BinaryFormat::MachO), nullptr);
  const auto *Print =
      libcPrototype("__stdio_common_vfprintf", BinaryFormat::COFF);
  ASSERT_NE(Print, nullptr);
  ASSERT_EQ(Print->ParamCount, 5u);
  EXPECT_TRUE(isPointerType(Print->Params[3]));
  EXPECT_EQ(Print->Params[3], "_locale_t");
}

TEST(LibCPrototype, WindowsStartupAndWideStdioUseTheUCRTDeclarations) {
  EXPECT_STREQ(headerFor("_exit", BinaryFormat::COFF), "stdlib.h");
  EXPECT_STREQ(headerFor("_exit", BinaryFormat::ELF), "unistd.h");
  for (const auto *Name : {"_seh_filter_dll", "_seh_filter_exe"}) {
    const auto *Filter = libcPrototype(Name, BinaryFormat::COFF);
    ASSERT_NE(Filter, nullptr);
    ASSERT_EQ(Filter->ParamCount, 2u);
    EXPECT_EQ(Filter->Params[0], "unsigned long");
    EXPECT_EQ(Filter->Params[1], "struct _EXCEPTION_POINTERS *");
  }
  for (const auto &[Name, Count] :
       {std::pair{"__stdio_common_vfwprintf_p", 5},
        std::pair{"__stdio_common_vfwscanf", 5},
        std::pair{"__stdio_common_vswprintf_s", 6},
        std::pair{"__stdio_common_vswscanf", 6},
        std::pair{"__stdio_common_vsnwprintf_s", 7}}) {
    SCOPED_TRACE(Name);
    const auto *P = libcPrototype(Name, BinaryFormat::COFF);
    ASSERT_NE(P, nullptr);
    ASSERT_EQ(P->ParamCount, Count);
    EXPECT_FALSE(P->Variadic);
    EXPECT_EQ(P->Params[0], "uint64_t");
    EXPECT_EQ(P->Params[Count - 3], "const wchar_t *");
    EXPECT_EQ(P->Params[Count - 2], "_locale_t");
    EXPECT_EQ(P->Params[Count - 1], "char *");
    EXPECT_TRUE(windowsHeadersDeclare(Name));
  }
  EXPECT_TRUE(windowsHeadersDeclare("_vfwscanf_l"));
  EXPECT_TRUE(windowsHeadersDeclare("_get_startup_argv_mode"));
  EXPECT_FALSE(windowsHeadersDeclare("__stdio_common_vfwprintf_unknown"));
  EXPECT_FALSE(windowsHeadersDeclare("_vfwscanf_local"));
}

TEST(LibCPrototype, WindowsSetjmpKeepsItsCountedVariadicTail) {
  const auto *Prototype = libcPrototype("_setjmp3", BinaryFormat::COFF);
  ASSERT_NE(Prototype, nullptr);
  EXPECT_EQ(Prototype->Return, "int");
  EXPECT_EQ(Prototype->ParamCount, 2u);
  EXPECT_EQ(Prototype->Params[0], "int *");
  EXPECT_EQ(Prototype->Params[1], "int");
  EXPECT_TRUE(Prototype->Variadic);
  EXPECT_FALSE(Prototype->Winapi);
  EXPECT_EQ(libcPrototype("_setjmp3", BinaryFormat::ELF), nullptr);
  EXPECT_EQ(libcPrototype("_setjmp3", BinaryFormat::MachO), nullptr);
  EXPECT_EQ(varArgFixedCount("_setjmp3", LibCVariant::Windows), 2u);
  EXPECT_EQ(varArgFixedParamKind("_setjmp3", 0, LibCVariant::Windows),
            VarArgFixedParamKind::Pointer);
  EXPECT_EQ(varArgFixedParamKind("_setjmp3", 1, LibCVariant::Windows),
            VarArgFixedParamKind::Integer);
  EXPECT_EQ(varArgFixedParamKind("_setjmp3", 2, LibCVariant::Windows),
            VarArgFixedParamKind::Unknown);
  EXPECT_FALSE(libcArity("_setjmp3", LibCVariant::Windows));
  EXPECT_EQ(varArgFixedCount("_setjmp3", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("_setjmp3", LibCVariant::Darwin), 0u);
}

TEST(LibCPrototype, WindowsSnwprintfKeepsTheWideFormatAndOpenTail) {
  const auto *Prototype = libcPrototype("_snwprintf", BinaryFormat::COFF);
  ASSERT_NE(Prototype, nullptr);
  EXPECT_TRUE(Prototype->Variadic);
  EXPECT_EQ(Prototype->Return, "int");
  ASSERT_EQ(Prototype->ParamCount, 3u);
  EXPECT_EQ(Prototype->Params[0], "wchar_t *");
  EXPECT_EQ(Prototype->Params[1], "size_t");
  EXPECT_EQ(Prototype->Params[2], "const wchar_t *");
  const auto *Forward = libcVariadicForward(Prototype->Name);
  ASSERT_NE(Forward, nullptr);
  EXPECT_EQ(Forward->FixedCount, Prototype->ParamCount);
  for (unsigned I = 0; I < Prototype->ParamCount; ++I)
    EXPECT_EQ(Forward->Fixed[I], Prototype->Params[I]);
}

TEST(LibCPrototype, WindowsDriverCRTUsesExactFixedParameters) {
  for (const auto &[Name, Count] : {std::pair{"wcscat_s", 3u},
                                    {"wcscpy_s", 3u},
                                    {"wcsncat_s", 4u},
                                    {"wcsncpy_s", 4u},
                                    {"__C_specific_handler", 4u}}) {
    const auto *Prototype = libcPrototype(Name, BinaryFormat::COFF);
    ASSERT_NE(Prototype, nullptr) << Name;
    EXPECT_EQ(Prototype->ParamCount, Count) << Name;
    EXPECT_EQ(Prototype->Return,
              std::string_view(Name) == "__C_specific_handler"
                  ? "EXCEPTION_DISPOSITION"
                  : "int")
        << Name;
    EXPECT_FALSE(Prototype->Variadic) << Name;
    EXPECT_FALSE(Prototype->Winapi) << Name;
  }
  const auto *Wide = libcPrototype("wcscat_s", BinaryFormat::COFF);
  EXPECT_EQ(Wide->Params[1], "size_t");
}

TEST(LibCPrototype, PointerTypes) {
  EXPECT_TRUE(isPointerType("void *"));
  EXPECT_TRUE(isPointerType("const unsigned short **"));
  EXPECT_TRUE(isPointerType("int (*)(int, char **, char **)"));
  EXPECT_TRUE(isPointerType("void (**)(void)"));
  EXPECT_TRUE(isPointerType("int32_t (WINAPI *)(void *)"));
  EXPECT_FALSE(isPointerType("int"));
  EXPECT_FALSE(isPointerType("uintptr_t"));
  EXPECT_FALSE(isPointerType("size_t"));
}

TEST(LibCReturnsValue, ReadsTheDeclaredResult) {
  // A header's declaration.
  EXPECT_EQ(libcReturnsValue("calloc", LibCVariant::GNU), true);
  EXPECT_EQ(libcReturnsValue("atexit", LibCVariant::Windows), true);
  EXPECT_EQ(libcReturnsValue("free", LibCVariant::Windows), false);
  EXPECT_EQ(libcReturnsValue("qsort", LibCVariant::Darwin), false);
  // A function returning a pointer to a function returns a value.
  EXPECT_EQ(libcReturnsValue("signal", LibCVariant::GNU), true);
  // A prototype's result, in the image format it applies to.
  EXPECT_EQ(libcReturnsValue("_strtoi64", LibCVariant::Windows), true);
  EXPECT_EQ(libcReturnsValue("_initterm", LibCVariant::Windows), false);
  EXPECT_FALSE(libcReturnsValue("_strtoi64", LibCVariant::GNU).has_value());
  EXPECT_EQ(libcReturnsValue("__libc_start_main", LibCVariant::GNU), true);
  // Neither declares it.
  EXPECT_FALSE(
      libcReturnsValue("neverd_unknown_routine", LibCVariant::GNU).has_value());
}

TEST(LibCResult, ReadsWhetherTheDeclaredResultIsAPointer) {
  // A header's declaration, a typedef's pointer too.
  EXPECT_EQ(libcResult("getenv", LibCVariant::GNU), LibCResult::Pointer);
  EXPECT_EQ(libcResult("malloc", LibCVariant::Windows), LibCResult::Pointer);
  EXPECT_EQ(libcResult("signal", LibCVariant::GNU), LibCResult::Pointer);
  EXPECT_EQ(libcResult("newlocale", LibCVariant::GNU), LibCResult::Pointer);
  EXPECT_EQ(libcResult("strlen", LibCVariant::GNU), LibCResult::Value);
  EXPECT_EQ(libcResult("pthread_self", LibCVariant::GNU), LibCResult::Value);
  EXPECT_EQ(libcResult("free", LibCVariant::Darwin), LibCResult::Void);
  // A prototype's result, in the image format it applies to.
  EXPECT_EQ(libcResult("__acrt_iob_func", LibCVariant::Windows),
            LibCResult::Pointer);
  EXPECT_EQ(libcResult("__getmainargs", LibCVariant::Windows),
            LibCResult::Value);
  EXPECT_EQ(libcResult("_initterm", LibCVariant::Windows), LibCResult::Void);
  EXPECT_EQ(libcResult("_onexit", LibCVariant::Windows), LibCResult::Pointer);
  EXPECT_FALSE(libcResult("__acrt_iob_func", LibCVariant::GNU).has_value());
  EXPECT_FALSE(
      libcResult("neverd_unknown_routine", LibCVariant::GNU).has_value());
}

TEST(LibCResult, ReadsWhatADeclaredPointerPointsTo) {
  // By a header's declaration, whatever it calls constant.
  EXPECT_EQ(libcResultPointee("strdup", LibCVariant::GNU),
            LibCPointee::Characters);
  EXPECT_EQ(libcResultPointee("inet_ntop", LibCVariant::GNU),
            LibCPointee::Characters);
  EXPECT_EQ(libcResultPointee("malloc", LibCVariant::Darwin),
            LibCPointee::Anything);
  EXPECT_EQ(libcResultPointee("fopen", LibCVariant::GNU), LibCPointee::Other);
  EXPECT_EQ(libcResultPointee("wcsdup", LibCVariant::GNU), LibCPointee::Other);
  EXPECT_EQ(libcResultPointee("signal", LibCVariant::GNU), LibCPointee::Other);
  // By a prototype of the runtime tables, and through a large-file name.
  EXPECT_EQ(libcResultPointee("__strcpy_chk", LibCVariant::GNU),
            LibCPointee::Characters);
  EXPECT_EQ(libcResultPointee("__memcpy_chk", LibCVariant::GNU),
            LibCPointee::Anything);
  EXPECT_EQ(libcResultPointee("__acrt_iob_func", LibCVariant::Windows),
            LibCPointee::Other);
  EXPECT_EQ(libcResultPointee("fopen64", LibCVariant::GNU), LibCPointee::Other);
  // Another result is no pointer, and neither is one nothing declares.
  EXPECT_EQ(libcResultPointee("strlen", LibCVariant::GNU),
            LibCPointee::NoPointer);
  EXPECT_EQ(libcResultPointee("free", LibCVariant::GNU),
            LibCPointee::NoPointer);
  EXPECT_EQ(libcResultPointee("neverd_unknown_routine", LibCVariant::GNU),
            LibCPointee::NoPointer);
}

TEST(LibCReturnsValue, TheGeneratedTableNamesOnlyKnownRoutines) {
#define NEVERD_LIBC_RETURN_KIND(NAME, KIND) EXPECT_TRUE(isKnownFunction(NAME));
#include "neverd/libc/LibCReturnKinds.inc"
#undef NEVERD_LIBC_RETURN_KIND
}

TEST(MinGWHeaderFunctions, NamesWhatTheHeadersDeclare) {
  // mingw-w64's own routines, the runtime's and the C library's.
  EXPECT_TRUE(mingwHeadersDeclare("__mingw_printf"));
  EXPECT_TRUE(mingwHeadersDeclare("_lock_file"));
  EXPECT_TRUE(mingwHeadersDeclare("_onexit"));
  EXPECT_TRUE(mingwHeadersDeclare("printf"));
  // The start-up code's internals and a program's own names are not.
  EXPECT_FALSE(mingwHeadersDeclare("_pei386_runtime_relocator"));
  EXPECT_FALSE(mingwHeadersDeclare("main"));
  EXPECT_FALSE(mingwHeadersDeclare("sub_140001000"));
}

TEST(VarArgFixedCount, IsoAliasesTakeTheStandardRoutinesArguments) {
  EXPECT_EQ(varArgFixedCount("__isoc99_scanf", LibCVariant::GNU), 1u);
  EXPECT_EQ(varArgFixedCount("__isoc99_sscanf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("__isoc23_fscanf", LibCVariant::GNU), 2u);
  EXPECT_EQ(varArgFixedCount("__isoc99_vscanf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("__syslog_chk", LibCVariant::GNU), 3u);
  EXPECT_TRUE(isVaListConsumer("isoc99_vsscanf"));
  EXPECT_TRUE(isVaListConsumer("__isoc23_vfscanf"));
  EXPECT_FALSE(isVaListConsumer("isoc99_sscanf"));
  EXPECT_EQ(varArgFixedParamKind("__isoc99_fscanf", 0, LibCVariant::GNU),
            VarArgFixedParamKind::Pointer);
  // The Universal CRT's printf implementation takes a va_list.
  EXPECT_EQ(varArgFixedCount("__stdio_common_vfprintf", LibCVariant::GNU), 0u);
  EXPECT_EQ(varArgFixedCount("__stdio_common_vsscanf", LibCVariant::GNU), 0u);
  EXPECT_TRUE(isVaListConsumer("stdio_common_vfprintf"));
}

TEST(ObjectPointerParameter, HeadersSayWhichParametersTakePointers) {
  EXPECT_TRUE(isObjectPointerParameter("memcpy", 0, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("memcpy", 1, LibCVariant::GNU));
  EXPECT_FALSE(isObjectPointerParameter("memcpy", 2, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("__memcpy", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("fputs", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("strtol", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("pthread_create", 3, LibCVariant::GNU));
  // A function pointer and a va_list have their own rules.
  EXPECT_FALSE(isObjectPointerParameter("qsort", 3, LibCVariant::GNU));
  EXPECT_FALSE(isObjectPointerParameter("pthread_create", 2, LibCVariant::GNU));
  EXPECT_FALSE(isObjectPointerParameter("signal", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("vprintf", 0, LibCVariant::GNU));
  EXPECT_FALSE(isObjectPointerParameter("vprintf", 1, LibCVariant::GNU));
  EXPECT_FALSE(
      isObjectPointerParameter("not_a_libc_function", 0, LibCVariant::GNU));
}

TEST(ObjectPointerParameter, SocketAddressesTakeTheirPointers) {
  // glibc declares a socket function's address as a transparent union of
  // the sockaddr pointers under _GNU_SOURCE, which the units define: the
  // union takes a machine integer converted to a pointer, as each member.
  EXPECT_TRUE(isObjectPointerParameter("bind", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("connect", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("accept", 1, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("sendto", 4, LibCVariant::GNU));
  EXPECT_TRUE(isObjectPointerParameter("recvfrom", 4, LibCVariant::GNU));
  EXPECT_FALSE(isObjectPointerParameter("bind", 2, LibCVariant::GNU));
}

TEST(FunctionPointerParameter, StandardCallbacks) {
  EXPECT_EQ(functionPointerParameter("qsort", 3, LibCVariant::GNU),
            "int (*)(const void *, const void *)");
  EXPECT_EQ(functionPointerParameter("_qsort", 3, LibCVariant::GNU),
            "int (*)(const void *, const void *)");
  EXPECT_EQ(functionPointerParameter("signal", 1, LibCVariant::GNU),
            "void (*)(int)");
  EXPECT_EQ(functionPointerParameter("pthread_create", 2, LibCVariant::GNU),
            "void *(*)(void *)");
  EXPECT_FALSE(
      functionPointerParameter("qsort", 0, LibCVariant::GNU).has_value());
  EXPECT_FALSE(
      functionPointerParameter("printf", 0, LibCVariant::GNU).has_value());
  // Each names a function its header declares.
  for (const char *Name :
       {"atexit", "on_exit", "qsort", "bsearch", "signal", "pthread_create",
        "pthread_once", "thrd_create", "tsearch", "scandir", "dl_iterate_phdr",
        "makecontext"})
    EXPECT_TRUE(isKnownFunction(Name)) << Name;
}

// =====================================================================
// isMemCopyName / isMemSetName
// =====================================================================

TEST(IsMemCopyName, RecognizesCopyFamily) {
  EXPECT_TRUE(isMemCopyName("memcpy"));
  EXPECT_TRUE(isMemCopyName("memmove"));
  EXPECT_TRUE(isMemCopyName("memcpy_chk"));
  EXPECT_TRUE(isMemCopyName("memmove_chk"));
  EXPECT_TRUE(isMemCopyName("_memcpy"));
  EXPECT_TRUE(isMemCopyName("__memcpy"));
}

TEST(IsMemCopyName, RejectsUnrelated) {
  EXPECT_FALSE(isMemCopyName("memset"));
  EXPECT_FALSE(isMemCopyName("memcmp"));
  EXPECT_FALSE(isMemCopyName("strlen"));
  EXPECT_FALSE(isMemCopyName(""));
}

TEST(IsMemSetName, RecognizesSetFamily) {
  EXPECT_TRUE(isMemSetName("memset"));
  EXPECT_TRUE(isMemSetName("memset_chk"));
  EXPECT_TRUE(isMemSetName("_memset"));
  EXPECT_TRUE(isMemSetName("__memset"));
}

TEST(IsMemSetName, RejectsUnrelated) {
  EXPECT_FALSE(isMemSetName("memcpy"));
  EXPECT_FALSE(isMemSetName("memmove"));
  EXPECT_FALSE(isMemSetName(""));
}

// =====================================================================
// isNoReturnFunction / isReturnsTwiceFunction
// =====================================================================

TEST(IsNoReturnFunction, Terminators) {
  EXPECT_TRUE(isNoReturnFunction("abort"));
  EXPECT_TRUE(isNoReturnFunction("exit"));
  EXPECT_TRUE(isNoReturnFunction("_exit"));
  EXPECT_TRUE(isNoReturnFunction("longjmp"));
  EXPECT_TRUE(isNoReturnFunction("_longjmp"));
  // A fortified longjmp or siglongjmp calls glibc's checked longjmp.
  EXPECT_TRUE(isNoReturnFunction("__longjmp_chk"));
}

TEST(IsNoReturnFunction, WindowsNonlocalJumpFamily) {
  for (const char *Name : {"_longjmpex", "longjmpex", "__mingw_longjmp"}) {
    SCOPED_TRACE(Name);
    EXPECT_TRUE(isNoReturnFunction(Name));
    EXPECT_FALSE(isReturnsTwiceFunction(Name));
  }
  for (const char *Name : {"_setjmp3", "_setjmpex", "__intrinsic_setjmp",
                           "__intrinsic_setjmpex", "__mingw_setjmp"}) {
    SCOPED_TRACE(Name);
    EXPECT_TRUE(isReturnsTwiceFunction(Name));
    EXPECT_FALSE(isNoReturnFunction(Name));
  }
  for (const char *Name :
       {"my_setjmp3", "longjmpex_cleanup", "mingw_setjmp_init"}) {
    SCOPED_TRACE(Name);
    EXPECT_FALSE(isReturnsTwiceFunction(Name));
    EXPECT_FALSE(isNoReturnFunction(Name));
  }
}

TEST(IsNoReturnFunction, ItaniumCxxTerminators) {
  EXPECT_TRUE(isNoReturnFunction("_ZSt9terminatev"));
  EXPECT_TRUE(isNoReturnFunction("__cxa_call_terminate"));
  EXPECT_TRUE(isNoReturnFunction("__clang_call_terminate"));
}

TEST(IsNoReturnFunction, BionicStartupDoesNotMakeEveryInitializerTerminal) {
  EXPECT_TRUE(isNoReturnFunction("__libc_init"));
  EXPECT_FALSE(isNoReturnFunction("__libc_init_common"));
  EXPECT_FALSE(isNoReturnFunction("__libc_init_globals"));
  EXPECT_FALSE(isNoReturnFunction("__libc_init_scudo"));
}

TEST(IsNoReturnFunction, RustRoutinesDeclaredToReturnNever) {
  // v0 names in ELF and Mach-O spelling, a legacy name, a generic instance,
  // the panic_const family, and the panic handler std exports under its own
  // name or as a member of the synthetic `__rustc` crate.
  for (const char *Name :
       {"_RNvNtCsbAqs9W1eE8G_4core6option13unwrap_failed",
        "__RNvNtCsbAqs9W1eE8G_4core6option13unwrap_failed",
        "_ZN4core9panicking5panic17h0123456789abcdefE",
        "__RINvNtCsbAqs9W1eE8G_4core9panicking13assert_failedyyEB4_",
        "__RNvNtNtCsbAqs9W1eE8G_4core9panicking11panic_const"
        "24panic_const_add_overflow",
        "_RNvNtNtCs123_4core3num9int_log1030panic_for_nonpositive_argument",
        "_RNvNtCs123_4core3num23from_str_radix_panic_ct",
        "_RNvNtCs123_4core3num23from_str_radix_panic_rt",
        "_RNvNtCs123_4core3num22from_ascii_radix_panic",
        "_RNvNvNvNtCs123_4core4cell22panic_already_borrowed8do_panic7runtime",
        "_RNvNvNvNtNtCs123_4core5slice5index16slice_index_fails1_8do_"
        "panic7runtime",
        "_RNvNvMNtCs123_4core5sliceSp15copy_from_slice17len_mismatch_fail",
        "_RNvNvNvNvMNtCs123_4core5sliceSp15copy_from_slice17len_mismatch_fail"
        "8do_panic7runtime",
        "__RNvNtNtCsbAqs9W1eE8G_4core5slice5index16slice_index_fail",
        "__RNvNtCsl2jJwwz0T1e_5alloc7raw_vec12handle_error",
        "__RNvCs9wFQrvczXsK_7___rustc17rust_begin_unwind",
        "_rust_begin_unwind"}) {
    SCOPED_TRACE(Name);
    EXPECT_TRUE(isNoReturnFunction(Name));
  }
  // std::thread::panicking, std::panicking::panic_count::increase and
  // std::process::id return; __rust_start_panic returns when no unwinder
  // takes the panic; a crate's own `panicking::panic` is not core's.
  for (const char *Name :
       {"_RNvNtCs123_4core3num20from_str_radix_panic",
        "_RNvNvNvNtCs123_4user4cell22panic_already_borrowed8do_panic7runtime",
        "_RNvNtCsgejaSCmAoRz_3std6thread9panicking",
        "__RNvNtNtCsgejaSCmAoRz_3std9panicking11panic_count8increase",
        "_RNvNtCsgejaSCmAoRz_3std7process2id",
        "__RNvCs9wFQrvczXsK_7___rustc18___rust_start_panic",
        "_RNvNtCs1a2b3c4d5e6_7mycrate9panicking5panic"}) {
    SCOPED_TRACE(Name);
    EXPECT_FALSE(isNoReturnFunction(Name));
  }
}

TEST(IsNoReturnFunction, MsvcGsHelpers) {
  EXPECT_TRUE(isNoReturnFunction("report_gsfailure"));
  EXPECT_TRUE(isNoReturnFunction("_report_gsfailure"));
  EXPECT_TRUE(isNoReturnFunction("raise_securityfailure"));
  EXPECT_TRUE(isNoReturnFunction("_raise_securityfailure"));
  // It returns when it ends another process; only the helpers' own call,
  // with the current process's pseudo-handle, does not.
  EXPECT_FALSE(isNoReturnFunction("TerminateProcess"));
}

TEST(IsNoReturnFunction, MicrosoftRuntimeTerminators) {
  EXPECT_TRUE(isNoReturnFunction("_amsg_exit"));
  EXPECT_TRUE(isNoReturnFunction("_invoke_watson"));
  EXPECT_TRUE(isNoReturnFunction("_invalid_parameter_noinfo_noreturn"));
  EXPECT_TRUE(isNoReturnFunction("__std_terminate"));
  // A program's own function may take the name terminate.
  EXPECT_FALSE(isNoReturnFunction("terminate"));
  EXPECT_FALSE(isNoReturnFunction("unexpected"));
  for (const auto *Name : {"_o__exit", "_o__invalid_parameter_noinfo_noreturn",
                           "_o_abort", "_o_exit", "_o_terminate"})
    EXPECT_TRUE(isNoReturnFunction(Name)) << Name;
  EXPECT_FALSE(isNoReturnFunction("_o_TerminateProcess"));
  EXPECT_FALSE(isNoReturnFunction("_o_unreviewed_abort"));
}

TEST(IsNoReturnFunction, SometimesReturningExcluded) {
  EXPECT_FALSE(isNoReturnFunction("warn"));
  EXPECT_FALSE(isNoReturnFunction("warnx"));
  EXPECT_FALSE(isNoReturnFunction("printf"));
}

TEST(IsNoReturnFunction, ProgramDefinableNames) {
  // <err.h> is no standard's: a program may define err for itself.  The
  // routines the C standard or POSIX reserve, and the implementation's own
  // names, never return wherever they are defined.
  for (const char *Name :
       {"err", "errx", "verr", "verrx", "errc", "verrc", "abort2", "_err"}) {
    EXPECT_TRUE(isNoReturnFunction(Name)) << Name;
    EXPECT_TRUE(isProgramDefinableNoReturn(Name)) << Name;
  }
  for (const char *Name : {"exit", "_exit", "_Exit", "abort", "longjmp",
                           "siglongjmp", "pthread_exit", "__assert_fail",
                           "__stack_chk_fail", "__cxa_throw", "warn"})
    EXPECT_FALSE(isProgramDefinableNoReturn(Name)) << Name;
}

TEST(IsNoReturnTarget, ASharedCLibraryIsAnotherModulesLibrary) {
  BinaryImage Img;
  EXPECT_FALSE(importsSharedCLibrary(Img));
  for (const char *Library :
       {"libc.so.6", "libc.so", "libc.so.7", "libc.musl-x86_64.so.1",
        "/usr/lib/libSystem.B.dylib"}) {
    Img.DynInfo.NeededLibs = {"libm.so.6", Library};
    EXPECT_TRUE(importsSharedCLibrary(Img)) << Library;
  }
  // The C library itself defines its own routines.
  Img.DynInfo.SOName = "libc.so.6";
  EXPECT_FALSE(importsSharedCLibrary(Img));
  Img.DynInfo.SOName.clear();
  Img.DynInfo.NeededLibs = {"libm.so.6", "libcrypt.so.1", "libcap.so.2"};
  EXPECT_FALSE(importsSharedCLibrary(Img));
}

TEST(IsNoReturnTarget, AProgramsOwnErrIsNoCLibraryRoutine) {
  // gawk defines its own err, which exits only when asked to, and takes its
  // C library from libc.so.6: <err.h>'s name says nothing about it.  A
  // static image's err is its C library's copy, an import is the library's
  // routine, and exit is reserved, so a program's own exit never returns.
  constexpr va_t ErrVA = 0x1010;
  constexpr va_t ExitVA = 0x1020;
  constexpr va_t ImportStubVA = 0x1030;
  for (const bool Shared : {false, true})
    for (const bool Restricted : {false, true}) {
      SCOPED_TRACE(Shared);
      SCOPED_TRACE(Restricted);
      BinaryImage Img;
      Segment Text;
      Text.VA = 0x1000;
      Text.Size = 0x100;
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Text.Data.resize(Text.Size);
      Img.Segments.push_back(std::move(Text));
      if (Shared)
        Img.DynInfo.NeededLibs = {"libc.so.6"};
      // A restricted (`--func`) load answers each target lazily.
      if (Restricted)
        Img.LoadOnlyFunctionEntries = {ErrVA};
      Img.Imports.push_back({"", "errx", 0, 0});
      ASSERT_TRUE(Img.recordImportStub(ImportStubVA, 0));
      Symbol Err = Symbol::makeFunc(ErrVA);
      Err.Name = "err";
      Img.Symbols.push_back(std::move(Err));
      Symbol Exit = Symbol::makeFunc(ExitVA);
      Exit.Name = "exit";
      Img.Symbols.push_back(std::move(Exit));
      EXPECT_EQ(isNoReturnTarget(Img, ErrVA), !Shared);
      EXPECT_TRUE(isNoReturnTarget(Img, ExitVA));
      EXPECT_TRUE(isNoReturnTarget(Img, ImportStubVA));
      const NoReturnTargetIndex Index(Img);
      EXPECT_EQ(Index.contains(Img, ErrVA), !Shared);
      EXPECT_TRUE(Index.contains(Img, ExitVA));
      EXPECT_TRUE(Index.contains(Img, ImportStubVA));
    }
}

TEST(LibCNames, CloneTakesFourFixedArgumentsAndAtMostThreeMore) {
  // Linux's clone takes its function, stack, flags and argument, then the
  // thread-id pointers and TLS descriptor its flags ask for.  Unknown, a
  // stub that jumps to it called it with no arguments.
  EXPECT_TRUE(isKnownFunction("clone"));
  EXPECT_EQ(varArgFixedCount("clone", LibCVariant::GNU), 4u);
  const LibCVariadicForward *Forward = libcVariadicForward("clone");
  ASSERT_NE(Forward, nullptr);
  EXPECT_EQ(Forward->TheKind, LibCVariadicForward::Kind::Bounded);
  EXPECT_EQ(Forward->FixedCount, 4u);
  EXPECT_EQ(Forward->Count, 3u);
  EXPECT_TRUE(variadicIn(*Forward, LibCVariant::GNU));
  EXPECT_TRUE(variadicIn(*Forward, LibCVariant::Musl));
  EXPECT_FALSE(variadicIn(*Forward, LibCVariant::Darwin));
}

TEST(IsNoReturnTarget, ResolvesImportVeneerAndStaticSymbol) {
  constexpr va_t ImportStubVA = 0x1010;
  constexpr va_t StaticExitVA = 0x1020;
  constexpr va_t ReturningVA = 0x1030;

  BinaryImage Img;
  Segment Text;
  Text.VA = 0x1000;
  Text.Size = 0x100;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  Img.Segments.push_back(std::move(Text));

  Img.Imports.push_back({"libSystem.B.dylib", "_abort", 0, 0});
  ASSERT_TRUE(Img.recordImportStub(ImportStubVA, 0));

  Symbol StaticExit = Symbol::makeFunc(StaticExitVA);
  StaticExit.Name = "_exit";
  Img.Symbols.push_back(std::move(StaticExit));
  Symbol Returning = Symbol::makeFunc(ReturningVA);
  Returning.Name = "warn";
  Img.Symbols.push_back(std::move(Returning));

  EXPECT_TRUE(isNoReturnTarget(Img, ImportStubVA));
  EXPECT_TRUE(isNoReturnTarget(Img, StaticExitVA));
  EXPECT_FALSE(isNoReturnTarget(Img, ReturningVA));
  EXPECT_FALSE(isNoReturnTarget(Img, InvalidVA));
}

TEST(IsNoReturnTarget, ACookieCheckReportsAMismatchThroughNoReturn) {
  // A static CRT's `__report_gsfailure` often has no name; the loader finds
  // it as what the image's checked `__security_check_cookie` jumps to on a
  // mismatch.  Both the live lookup and the index read it as no-return.
  constexpr va_t FailureVA = 0x1040;
  BinaryImage Img;
  Segment Text;
  Text.VA = 0x1000;
  Text.Size = 0x100;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  Img.Segments.push_back(std::move(Text));
  Img.DynInfo.SecurityFailureVAs = {FailureVA};

  EXPECT_TRUE(isNoReturnTarget(Img, FailureVA));
  EXPECT_FALSE(isNoReturnTarget(Img, FailureVA + 0x10));
  const NoReturnTargetIndex Index(Img);
  EXPECT_TRUE(Index.contains(Img, FailureVA));
  EXPECT_FALSE(Index.contains(Img, FailureVA + 0x10));
}

TEST(IsNoReturnTarget, KernelExitNeedsAStatedKernelDefinition) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.addSymbol("do_exit", 0x1000, 4, true);
  Img.addSymbol("do_exit_helper", 0x1004, 4, true);
  Img.addSymbol("kthread_exit", 0x1008, 4, false);
  Img.addSymbol("vpanic", 0x100c, 4, true).Origin = NameOrigin::Synthesized;
  EXPECT_FALSE(isNoReturnTarget(Img, 0x1000));
  EXPECT_FALSE(NoReturnTargetIndex(Img).contains(Img, 0x1000));
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const NoReturnTargetIndex Index(Img);
  for (va_t Addr : {0x1000, 0x1004, 0x1008, 0x100c}) {
    EXPECT_EQ(isNoReturnTarget(Img, Addr), Addr == 0x1000);
    EXPECT_EQ(Index.contains(Img, Addr), Addr == 0x1000);
  }
}

TEST(IsNoReturnTarget, KernelPanicAndContextTransfersNeedExactDefinitions) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  va_t Next = 0x1000;
  for (const char *Name :
       {"skb_panic", "skb_under_panic", "skb_over_panic", "__panic_unhandled",
        "nmi_panic_self_stop", "local_cpu_stop", "__hyp_call_panic",
        "__kvm_nvhe___host_enter", "__kvm_nvhe___kvm_host_psci_cpu_entry",
        "rust_helper_BUG", "kunit_try_catch_throw"}) {
    Img.addSymbol(Name, Next, 4, true);
    EXPECT_FALSE(isNoReturnTarget(Img, Next)) << Name;
    Next += 4;
  }
  const va_t End = Next;
  for (const char *Name : {"__udelay", "skb_panic_counter", "rust_helper_WARN",
                           "__kvm_nvhe___host_enter_restore_full"}) {
    Img.addSymbol(Name, Next, 4, true);
    Next += 4;
  }
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const NoReturnTargetIndex Index(Img);
  for (va_t PC = 0x1000; PC < Next; PC += 4) {
    EXPECT_EQ(isNoReturnTarget(Img, PC), PC < End) << PC;
    EXPECT_EQ(Index.contains(Img, PC), PC < End) << PC;
  }
}

TEST(IsNoReturnTarget, IndexPreservesFirstNamesAndImportPrecedence) {
  BinaryImage Img;
  Segment Text;
  Text.VA = 0x1000;
  Text.Size = 0x1000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  Img.Segments.push_back(std::move(Text));
  auto ImportAt = [&](va_t Address, const char *Name) {
    Import Imp;
    Imp.Name = Name;
    Imp.IATAddr = Address;
    Img.Imports.push_back(std::move(Imp));
  };
  ImportAt(0x1000, "warn");
  ImportAt(0x1000, "abort");
  ImportAt(0x1100, "_abort");
  ImportAt(0x1100, "warn");
  ImportAt(0x1200, "");
  ImportAt(0x1200, "abort");
  ImportAt(0x1700, "warn");
  ImportAt(0x1800, "abort");
  ImportAt(0, "abort");
  ImportAt(InvalidVA, "abort");
  Img.ImportStubIndices[0x1000] = 1;
  Img.ImportStubIndices[0x1200] = 1;
  Img.ImportStubIndices[0x1300] = 1;
  Img.ImportStubIndices[0x1400] = Img.Imports.size();
  Img.ImportStubIndices[0x1900] = Img.Imports.size();
  auto SymbolAt = [&](va_t Address, const char *Name) {
    Symbol Sym;
    Sym.Addr = Address;
    Sym.Name = Name;
    Img.Symbols.push_back(std::move(Sym));
  };
  SymbolAt(0x1500, "warn");
  SymbolAt(0x1500, "abort");
  SymbolAt(0x1600, "_exit");
  SymbolAt(0x1600, "warn");
  SymbolAt(0x1700, "abort");
  SymbolAt(0x1800, "warn");
  SymbolAt(0x1900, "__cxa_call_terminate");
  SymbolAt(0x2000, "");
  SymbolAt(0x2000, "abort");
  SymbolAt(InvalidVA, "abort");

  const NoReturnTargetIndex Index(Img);
  // Zero is what an import without a slot states, not an address of it.
  const std::pair<va_t, bool> Cases[] = {
      {0, false},      {0x1000, false},   {0x1100, true},  {0x1200, false},
      {0x1300, true},  {0x1400, false},   {0x1500, false}, {0x1600, true},
      {0x1700, true},  {0x1800, true},    {0x1900, true},  {0x2000, false},
      {0x9999, false}, {InvalidVA, false}};
  for (const auto &[Address, Expected] : Cases) {
    SCOPED_TRACE(Address);
    EXPECT_EQ(isNoReturnTarget(Img, Address), Expected);
    EXPECT_EQ(Index.contains(Img, Address), Expected);
  }
}

TEST(IsNoReturnTarget, KeepsFirstSymbolAndExportAtEachFullWidthAddress) {
  BinaryImage Img;
  Img.Symbols = {{"warn", 64},
                 {"abort", 63},
                 {"warn", 0},
                 {"_exit", InvalidVA - 1},
                 {"warn", InvalidVA - 2},
                 {"abort", 0},
                 {"abort", 64},
                 {"abort", InvalidVA}};
  Img.Exports = {{"warn", 0, 65},
                 {"_exit", 0, 64},
                 {"_exit", 0, 65},
                 {"_exit", 0, InvalidVA - 2}};

  const NoReturnTargetIndex Index(Img);
  const std::pair<va_t, bool> Cases[] = {{0, false},
                                         {63, true},
                                         {64, true},
                                         {65, false},
                                         {InvalidVA - 2, true},
                                         {InvalidVA - 1, true},
                                         {InvalidVA, false}};
  for (const auto &[Address, Expected] : Cases) {
    SCOPED_TRACE(Address);
    EXPECT_EQ(isNoReturnTarget(Img, Address), Expected);
    EXPECT_EQ(Index.contains(Img, Address), Expected);
  }
}

TEST(IsNoReturnTarget, CodeRangesDoNotLimitFirstSymbolLookups) {
  BinaryImage Img;
  Img.KnownCodeRanges = {{0x2000, 0x2010}, {0x2010, 0x2020}};
  Img.Symbols = {{"section", 0x1000},       {"stop", 0x1000}, {"keep", 0x2010},
                 {"finish", InvalidVA - 1}, {"stop", 0x2010}, {"keep", 0x1000}};
  Img.Symbols.front().IsSection = true;
  std::vector<std::string> Seen;
  const NoReturnTargetIndex Index(Img, {}, [&](llvm::StringRef Name) {
    Seen.push_back(Name.str());
    return Name == "stop" || Name == "finish";
  });

  EXPECT_TRUE(Index.contains(Img, 0x1000));
  EXPECT_FALSE(Index.contains(Img, 0x2000));
  EXPECT_FALSE(Index.contains(Img, 0x2010));
  EXPECT_TRUE(Index.contains(Img, InvalidVA - 1));
  EXPECT_EQ(Seen, (std::vector<std::string>{"stop", "keep", "finish"}));
}

TEST(IsNoReturnTarget, VeneerIndexUsesTheSameEntryAdmissionAsLiveLookup) {
  for (Arch A : {Arch::X64, Arch::AArch64, Arch::ARM}) {
    for (unsigned Case = 0; Case < 5; ++Case) {
      SCOPED_TRACE(::testing::Message() << unsigned(A) << ':' << Case);
      BinaryImage Img;
      Img.Arch = A;
      if (A == Arch::ARM)
        Img.Mode = InstructionMode::Thumb;
      Segment Text;
      Text.VA = 0x1000;
      Text.Size = 0x100;
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Text.Data.resize(Text.Size);
      if (Case != 1)
        Img.Segments.push_back(std::move(Text));
      Import Imp;
      Imp.Name = "abort";
      Imp.IATAddr = 0x3000;
      Img.Imports.push_back(std::move(Imp));
      const va_t Address = Case == 4 ? 0x1011 : 0x1010;
      Img.ImportStubIndices[Address] = 0;
      if (Case == 2)
        Img.DataInCode.insert(Address);
      if (Case == 3)
        Img.ContinuationCodeStarts.insert(Address);
      const NoReturnTargetIndex Index(Img);
      for (va_t Target : {Address, Address | va_t(1)}) {
        const bool Expected = Case == 0 || (Case == 4 && A == Arch::X64);
        const bool TaggedThumb = A == Arch::ARM && Case == 0;
        EXPECT_EQ(isNoReturnTarget(Img, Target),
                  Expected && (Target == Address || TaggedThumb));
        EXPECT_EQ(Index.contains(Img, Target), isNoReturnTarget(Img, Target));
      }
    }
  }
}

TEST(IsNoReturnTarget, UnregisteredX86VeneersAndSectionAliasesMatchLiveLookup) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Segment Text;
  Text.VA = 0x1000;
  Text.Size = 6;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data = {0xff, 0x25, 0xfa, 0x1f, 0, 0}; // jmp [rip + 0x1ffa]
  Img.Segments.push_back(std::move(Text));
  Import Imp;
  Imp.Name = "abort";
  Imp.IATAddr = 0x3000;
  Img.Imports.push_back(Imp);
  Symbol Section;
  Section.Addr = 0x4000;
  Section.Name = "abort";
  Section.IsSection = true;
  Img.Symbols.push_back(Section);
  Section.Addr = 0x5000;
  Section.Name = "warn";
  Img.Symbols.push_back(Section);
  Section.IsSection = false;
  Section.Name = "abort";
  Img.Symbols.push_back(Section);
  for (bool Restricted : {false, true}) {
    if (Restricted)
      Img.LoadOnlyFunctionEntries.insert(0x1000);
    const NoReturnTargetIndex Index(Img);
    for (const auto &[Address, Expected] : {std::pair<va_t, bool>{0x1000, true},
                                            {0x4000, false},
                                            {0x5000, true}}) {
      EXPECT_EQ(isNoReturnTarget(Img, Address), Expected);
      EXPECT_EQ(Index.contains(Img, Address), Expected);
      EXPECT_EQ(Index.contains(Img, Address), Expected);
    }
  }
  // An exact IAT entry takes precedence over the decoded veneer at its VA.
  Imp.Name = "warn";
  Imp.IATAddr = 0x1000;
  Img.Imports.push_back(Imp);
  const NoReturnTargetIndex Index(Img);
  EXPECT_FALSE(isNoReturnTarget(Img, 0x1000));
  EXPECT_FALSE(Index.contains(Img, 0x1000));
}

TEST(IsNoReturnTarget, ExactIATNamesPrecedeOtherStorageBindings) {
  for (bool NoReturn : {false, true}) {
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Segment Data;
    Data.VA = 0x1000;
    Data.Size = 8;
    Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Data.Data.resize(Data.Size);
    Img.Segments.push_back(std::move(Data));
    Img.Imports.push_back({"runtime", NoReturn ? "abort" : "warn", 0, 0x1000});
    Img.ImportPtrSlots[0x1000] = NoReturn ? "warn" : "abort";
    ASSERT_TRUE(Img.isValidImportStorageSlot(0x1000, "abort"));
    for (bool Restricted : {false, true}) {
      if (Restricted)
        Img.LoadOnlyFunctionEntries.insert(0x2000);
      const NoReturnTargetIndex Index(Img);
      EXPECT_EQ(isNoReturnTarget(Img, 0x1000), NoReturn);
      EXPECT_EQ(Index.contains(Img, 0x1000), NoReturn);
    }
  }
}

TEST(IsNoReturnTarget, NewIndexObservesChangedImageAndMismatchUsesLiveLookup) {
  BinaryImage Img, Other;
  constexpr va_t Target = 0x1234;
  Import Imp;
  Imp.Name = "abort";
  Imp.IATAddr = Target;
  Img.Imports.push_back(Imp);
  Imp.Name = "warn";
  Other.Imports.push_back(std::move(Imp));
  {
    const NoReturnTargetIndex Index(Img);
    EXPECT_TRUE(Index.contains(Img, Target));
    EXPECT_FALSE(Index.contains(Other, Target));
    Other.Imports[0].Name = "abort";
    EXPECT_TRUE(Index.contains(Other, Target));
  }
  Img.Imports[0].Name = "warn";
  const NoReturnTargetIndex Changed(Img);
  EXPECT_FALSE(Changed.contains(Img, Target));
  EXPECT_TRUE(Changed.contains(Other, Target));
  EXPECT_FALSE(Changed.contains(Other, InvalidVA));
}

TEST(IsNoReturnTarget, RestrictedLoadAnswersEachTargetOnDemand) {
  // `--func` skips the whole-image symbol walk and loads PDB names on demand.
  BinaryImage Img;
  Img.LoadOnlyFunctionEntries.insert(0x1000);
  Img.Symbols.push_back(Symbol::makeFunc(0x2000));
  Img.Symbols.back().Name = "abort";
  unsigned Lookups = 0;
  auto Resolve = [&](va_t Addr) -> std::optional<std::string> {
    ++Lookups;
    if (Addr == 0x3000)
      return std::string("__report_gsfailure");
    if (Addr == 0x4000)
      return std::string("helper");
    return std::nullopt;
  };
  const NoReturnTargetIndex Index(Img, Resolve);
  EXPECT_TRUE(Index.contains(Img, 0x2000));
  EXPECT_TRUE(Index.contains(Img, 0x3000));
  EXPECT_FALSE(Index.contains(Img, 0x4000));
  EXPECT_FALSE(Index.contains(Img, 0x5000));
  EXPECT_FALSE(Index.contains(Img, InvalidVA));
  const unsigned FirstLookups = Lookups;
  EXPECT_TRUE(Index.contains(Img, 0x3000));
  EXPECT_EQ(Lookups, FirstLookups) << "a target is resolved once";

  // Without a resolver only names already in the image count.
  const NoReturnTargetIndex Unnamed(Img);
  EXPECT_TRUE(Unnamed.contains(Img, 0x2000));
  EXPECT_FALSE(Unnamed.contains(Img, 0x3000));
  const auto All = NoReturnTargetIndex::QueryScope::AllFunctions;
  const NoReturnTargetIndex Discovery(All, Img);
  const NoReturnTargetIndex WithResolver(All, Img, Resolve);
  for (const va_t Address : {0x2000, 0x3000, 0x4000, 0x5000}) {
    EXPECT_EQ(Discovery.contains(Img, Address), Unnamed.contains(Img, Address));
    EXPECT_EQ(WithResolver.contains(Img, Address),
              Index.contains(Img, Address));
  }

  // A whole-image load has walked every symbol; the resolver is not asked.
  Img.LoadOnlyFunctionEntries.clear();
  Lookups = 0;
  const NoReturnTargetIndex Eager(Img, Resolve);
  EXPECT_TRUE(Eager.contains(Img, 0x2000));
  EXPECT_FALSE(Eager.contains(Img, 0x3000));
  EXPECT_EQ(Lookups, 0u);
}

TEST(IsNoReturnTarget, ExportsAndDeclaredPrototypesNameNoReturnRoutines) {
  // The kernel calls the ExRaiseStatus it exports, which no symbol names
  // without its PDB; the user declares AbandonRequest and PluginPanic
  // _Noreturn, which no table names.
  BinaryImage Img;
  Export Raise;
  Raise.Name = "ExRaiseStatus";
  Raise.Addr = 0x1000;
  Img.Exports.push_back(Raise);
  Export Exit;
  Exit.Name = "AbandonRequest";
  Exit.Addr = 0x2000;
  Img.Exports.push_back(Exit);
  Import Imported;
  Imported.Name = "PluginPanic";
  Imported.IATAddr = 0x3000;
  Img.Imports.push_back(Imported);
  const auto Declared = [](llvm::StringRef Name) {
    return Name == "AbandonRequest" || Name == "PluginPanic";
  };
  const NoReturnTargetIndex Tables(Img);
  EXPECT_TRUE(Tables.contains(Img, 0x1000));
  EXPECT_FALSE(Tables.contains(Img, 0x2000));
  EXPECT_FALSE(Tables.contains(Img, 0x3000));
  const NoReturnTargetIndex Prototypes(Img, {}, Declared);
  EXPECT_TRUE(Prototypes.contains(Img, 0x1000));
  EXPECT_TRUE(Prototypes.contains(Img, 0x2000));
  EXPECT_TRUE(Prototypes.contains(Img, 0x3000));
  EXPECT_TRUE(isNoReturnTarget(Img, 0x1000));
  // A restricted load answers each target the same way.
  Img.LoadOnlyFunctionEntries.insert(0x4000);
  const NoReturnTargetIndex Restricted(Img, {}, Declared);
  EXPECT_TRUE(Restricted.contains(Img, 0x1000));
  EXPECT_TRUE(Restricted.contains(Img, 0x2000));
  EXPECT_FALSE(Restricted.contains(Img, 0x4000));
}

TEST(IsReturnsTwiceFunction, SetjmpFamily) {
  EXPECT_TRUE(isReturnsTwiceFunction("vfork"));
  EXPECT_TRUE(isReturnsTwiceFunction("_vfork"));
  EXPECT_TRUE(isReturnsTwiceFunction("setjmp"));
  EXPECT_TRUE(isReturnsTwiceFunction("sigsetjmp"));
  EXPECT_TRUE(isReturnsTwiceFunction("_setjmp"));
  EXPECT_TRUE(isReturnsTwiceFunction("__sigsetjmp"));
}

TEST(IsReturnsTwiceFunction, RejectsUnrelated) {
  EXPECT_FALSE(isReturnsTwiceFunction("longjmp"));
  EXPECT_FALSE(isReturnsTwiceFunction("malloc"));
  EXPECT_FALSE(isReturnsTwiceFunction(""));
}

// A DI mode routine returns a double word on a 32-bit target, a TI mode one
// on a 64-bit target; one returning an int returns one register on either.
TEST(ReturnsDoubleWord, TakesTheTargetWord) {
  EXPECT_TRUE(returnsDoubleWord("__udivdi3", 4));
  EXPECT_FALSE(returnsDoubleWord("__udivdi3", 8));
  EXPECT_TRUE(returnsDoubleWord("__udivti3", 8));
  EXPECT_FALSE(returnsDoubleWord("__udivti3", 4));
  EXPECT_TRUE(returnsDoubleWord("__fixunsxfti", 8));
  EXPECT_TRUE(returnsDoubleWord("_aulldiv", 4));
  EXPECT_FALSE(returnsDoubleWord("__clzti2", 8));
  EXPECT_FALSE(returnsDoubleWord("__popcountti2", 8));
  EXPECT_FALSE(returnsDoubleWord("strcmp", 8));
}

// An AArch64 outline atomic returns its operand's width in X0, and only
// compare-and-swap has a 16-byte form, in X0:X1.
TEST(OutlineAtomicResultBytes, NamesTheOperandWidth) {
  EXPECT_EQ(outlineAtomicResultBytes("__aarch64_ldadd8_rel"), 8u);
  EXPECT_EQ(outlineAtomicResultBytes("__aarch64_ldadd8_relax"), 8u);
  EXPECT_EQ(outlineAtomicResultBytes("__aarch64_swp1_acq"), 1u);
  EXPECT_EQ(outlineAtomicResultBytes("__aarch64_ldset2_acq_rel"), 2u);
  EXPECT_EQ(outlineAtomicResultBytes("__aarch64_ldeor4_rel"), 4u);
  EXPECT_EQ(outlineAtomicResultBytes("__aarch64_ldclr8_acq"), 8u);
  EXPECT_EQ(outlineAtomicResultBytes("__aarch64_cas16_acq_rel"), 16u);
  EXPECT_FALSE(outlineAtomicResultBytes("__aarch64_ldadd16_rel"));
  EXPECT_FALSE(outlineAtomicResultBytes("__aarch64_ldadd8_seq_cst"));
  EXPECT_FALSE(outlineAtomicResultBytes("__aarch64_ldadd3_rel"));
  EXPECT_FALSE(outlineAtomicResultBytes("__aarch64_have_lse_atomics"));
  EXPECT_FALSE(outlineAtomicResultBytes("__aarch64_sme_state"));
  EXPECT_FALSE(outlineAtomicResultBytes("ldadd8_rel"));
}

TEST(ReturnsDoubleWord, ArmRuntimeDoubleResultsUseTheCorePair) {
  for (const char *Name :
       {"__aeabi_i2d", "__aeabi_ui2d", "__aeabi_l2d", "__aeabi_ul2d",
        "__aeabi_f2d", "__aeabi_dadd", "__aeabi_dsub", "__aeabi_drsub",
        "__aeabi_dmul", "__aeabi_ddiv"}) {
    EXPECT_TRUE(returnsDoubleWord(Name, 4)) << Name;
    EXPECT_FALSE(returnsDoubleWord(Name, 8)) << Name;
  }
  EXPECT_FALSE(returnsDoubleWord("__aeabi_d2f", 4));
  EXPECT_FALSE(returnsDoubleWord("__aeabi_dcmpeq", 4));
  EXPECT_FALSE(returnsDoubleWord("__aeabi_l2d_extra", 4));
}

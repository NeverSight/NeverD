//===- WindowsCRT.h - Windows runtime declarations -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Exact declarations of Windows runtime imports for call and type recovery.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIBC_WINDOWSCRT_H
#define NEVERD_LIBC_WINDOWSCRT_H

#include "neverd/libc/LibCNames.h"

#include <array>
#include <initializer_list>
#include <string_view>

namespace neverd::libc {

/// The prefix of the Universal CRT's stdio implementation routines, which the
/// inline printf and scanf of its headers call: `__stdio_common_vfprintf`
/// implements vfprintf and, like it, takes a va_list rather than `...`.
inline constexpr std::string_view kUCRTStdioPrefix = "stdio_common_";
// The reviewed conio and OS-state forms also forward a va_list. These are
// implementation-family prefixes, not a general rule for arbitrary _o_ names.
inline constexpr auto kUCRTCommonPrefixes =
    std::to_array<std::string_view>({kUCRTStdioPrefix, "conio_common_",
                                     "o___stdio_common_", "o___conio_common_"});
inline constexpr auto kUCRTCommonSuffixes =
    std::to_array<std::string_view>({"_s", "_p"});

/// The prototype of a routine a Windows C runtime DLL exports.
constexpr LibCPrototype
windowsCRTPrototype(std::string_view Name, std::string_view Return,
                    std::initializer_list<std::string_view> Params,
                    std::string_view Header = {}) {
  LibCPrototype Prototype = makeLibCPrototype(Name, Return, Params, Header);
  Prototype.Format = BinaryFormat::COFF;
  return Prototype;
}

/// The prototype of a Windows API routine, which is stdcall on 32-bit x86.
constexpr LibCPrototype
windowsAPIPrototype(std::string_view Name, std::string_view Return,
                    std::initializer_list<std::string_view> Params) {
  LibCPrototype Prototype = windowsCRTPrototype(Name, Return, Params);
  Prototype.Winapi = true;
  return Prototype;
}

/// The C declarations of the Windows C runtime routines a program's start-up
/// code and compiler-generated code call: the startup and exit, argument,
/// environment and stdio-stream routines of msvcrt.dll (which MinGW links)
/// and of the Universal CRT (api-ms-win-crt-*.dll), the exception helpers of
/// vcruntime, and the kernel32 routines the exception start-up and /GS
/// failure paths call.  They are those of corecrt_startup.h, corecrt.h,
/// stdio.h, vcruntime.h and the Windows SDK.
///
/// A `_PVFV`, `_PIFV` or `_onexit_t` is the function pointer it is; a
/// `_startupinfo *`,
/// `struct _EXCEPTION_POINTERS *` or a pointer to another structure the
/// routine fills or reads (`STARTUPINFOW`, `FILETIME`, `SLIST_HEADER`,
/// `CONTEXT`, `RUNTIME_FUNCTION`) a `void *`; a `va_list` the `char *` it is
/// on Windows; an `unsigned long` or `DWORD` a `uint32_t`, a `DWORD64` a
/// `uint64_t`, a `long` an `int32_t`, a `LARGE_INTEGER` an `int64_t`, a `BOOL`
/// an `int`, a `HANDLE` or `HMODULE` a `void *` and a `WCHAR` the
/// `uint16_t` it is on Windows.  They apply to a PE image alone, and no arity
/// is derived from them: `_lock` or `terminate` is a different routine of
/// another runtime.
/// Header-owned records and callback typedefs retain their source types:
/// equal integer widths alone do not make function-pointer types compatible.
inline constexpr auto kWindowsCRTPrototypes = std::to_array<LibCPrototype>({
    // Unlike swprintf, these Windows entry points have one fixed prefix
    // across the CRT and kernel providers. The remaining words are variadic.
    windowsCRTPrototype("_snwprintf", "int",
                        {"wchar_t *", "size_t", "const wchar_t *", "..."},
                        "stddef.h"),
    windowsCRTPrototype("_scwprintf", "int", {"const wchar_t *", "..."},
                        "stddef.h"),
    // vcruntime.h and the WDK km/crt/process.h declare the /GS startup
    // routine as void __cdecl __security_init_cookie(void).
    windowsCRTPrototype("__security_init_cookie", "void", {}),
    // MSVC's scalar/array allocation and unsized release on 32-bit x86.
    // Exact decorated names distinguish these one-argument cdecl overloads
    // from sized, aligned, placement and nothrow variants.
    windowsCRTPrototype("??2@YAPAXI@Z", "void *", {"uint32_t"}),
    windowsCRTPrototype("??_U@YAPAXI@Z", "void *", {"uint32_t"}),
    windowsCRTPrototype("??3@YAXPAX@Z", "void", {"void *"}),
    windowsCRTPrototype("??_V@YAXPAX@Z", "void", {"void *"}),
    // i386 _setjmp3(jmp_buf, count, ...) receives count additional DWORDs.
    // Its jmp_buf decays to int *, not a second context pointer. See
    // https://learn.microsoft.com/en-us/cpp/c-runtime-library/setjmp3
    windowsCRTPrototype("_setjmp3", "int", {"int *", "int", "..."}),
    // The i386 SEH-aware longjmp entry takes the same jump buffer.
    windowsCRTPrototype("_longjmpex", "void", {"int *", "int"}),
    // The callbacks saved by _setjmp3 each receive one jump-buffer pointer.
    // The VCRuntime throw entry takes the exception object and its ThrowInfo.
    // Each pops its arguments on i386.
    windowsAPIPrototype("_seh_longjmp_unwind", "void", {"void *"}),
    windowsAPIPrototype("_seh_longjmp_unwind4", "void", {"void *"}),
    windowsAPIPrototype("__CxxLongjmpUnwind", "void", {"void *"}),
    windowsAPIPrototype("_CxxThrowException", "void", {"void *", "void *"}),
    // msvcrt.dll start-up and exit.
    windowsCRTPrototype("__getmainargs", "int",
                        {"int *", "char ***", "char ***", "int", "void *"}),
    windowsCRTPrototype(
        "__wgetmainargs", "int",
        {"int *", "wchar_t ***", "wchar_t ***", "int", "void *"}, "stddef.h"),
    windowsCRTPrototype("__set_app_type", "void", {"int"}),
    // A callback's record pointer must agree with math.h's declaration;
    // replacing its pointee by void changes the C function-pointer type.
    windowsCRTPrototype("__setusermatherr", "void",
                        {"int (*)(struct _exception *)"}, "math.h"),
    windowsCRTPrototype("_initterm", "void",
                        {"void (**)(void)", "void (**)(void)"}),
    windowsCRTPrototype("_initterm_e", "int",
                        {"int (**)(void)", "int (**)(void)"}),
    windowsCRTPrototype("_amsg_exit", "void", {"int"}),
    windowsCRTPrototype("_onexit", "int (*)(void)", {"int (*)(void)"}),
    windowsCRTPrototype(
        "__dllonexit", "int (*)(void)",
        {"int (*)(void)", "void (***)(void)", "void (***)(void)"}),
    windowsCRTPrototype("_cexit", "void", {}),
    windowsCRTPrototype("_c_exit", "void", {}),
    windowsCRTPrototype("_lock", "void", {"int"}),
    windowsCRTPrototype("_unlock", "void", {"int"}),
    windowsCRTPrototype("___lc_codepage_func", "unsigned int", {}),
    windowsCRTPrototype("___mb_cur_max_func", "int", {}),
    windowsCRTPrototype("__iob_func", "FILE *", {}, "stdio.h"),
    windowsCRTPrototype("_errno", "int *", {}),
    windowsCRTPrototype("__p___argc", "int *", {}),
    windowsCRTPrototype("__p___argv", "char ***", {}),
    windowsCRTPrototype("__p___wargv", "wchar_t ***", {}, "stddef.h"),
    windowsCRTPrototype("__p__environ", "char ***", {}),
    windowsCRTPrototype("__p__wenviron", "wchar_t ***", {}, "stddef.h"),
    windowsCRTPrototype("__p___initenv", "char ***", {}),
    windowsCRTPrototype("__p__fmode", "int *", {}),
    windowsCRTPrototype("__p__commode", "int *", {}),
    // msvcrt.dll 64-bit conversions, which MinGW's strtoll, strtoull, wcstoll
    // and wcstoull forward to.
    windowsCRTPrototype("_strtoi64", "int64_t",
                        {"const char *", "char **", "int"}),
    windowsCRTPrototype("_strtoui64", "uint64_t",
                        {"const char *", "char **", "int"}),
    windowsCRTPrototype("_wcstoi64", "int64_t",
                        {"const wchar_t *", "wchar_t **", "int"}, "stddef.h"),
    windowsCRTPrototype("_wcstoui64", "uint64_t",
                        {"const wchar_t *", "wchar_t **", "int"}, "stddef.h"),
    // Bounds-checked wide strings (corecrt_wstring.h / sec_api/wchar_s.h).
    // errno_t is a 32-bit int; rsize_t is the target's size_t.
    windowsCRTPrototype("wcscat_s", "int",
                        {"wchar_t *", "size_t", "const wchar_t *"}, "wchar.h"),
    windowsCRTPrototype("wcscpy_s", "int",
                        {"wchar_t *", "size_t", "const wchar_t *"}, "wchar.h"),
    windowsCRTPrototype("wcsncat_s", "int",
                        {"wchar_t *", "size_t", "const wchar_t *", "size_t"},
                        "wchar.h"),
    windowsCRTPrototype("wcsncpy_s", "int",
                        {"wchar_t *", "size_t", "const wchar_t *", "size_t"},
                        "wchar.h"),
    // Preserve the header's disposition type (an enum in MSVC, an int macro
    // in MinGW) and nominal context pointers, including address-only uses.
    windowsCRTPrototype("__C_specific_handler", "EXCEPTION_DISPOSITION",
                        {"struct _EXCEPTION_RECORD *", "void *",
                         "struct _CONTEXT *", "struct _DISPATCHER_CONTEXT *"},
                        "excpt.h"),
    // Universal CRT start-up and exit.
    // These source enums still occupy one integer argument, but a separate
    // signed-int prototype need not be compatible with the header's enum.
    windowsCRTPrototype("_set_app_type", "void", {"enum _crt_app_type"},
                        "corecrt_startup.h"),
    windowsCRTPrototype("_configure_narrow_argv", "int",
                        {"enum _crt_argv_mode"}, "corecrt_startup.h"),
    windowsCRTPrototype("_configure_wide_argv", "int", {"enum _crt_argv_mode"},
                        "corecrt_startup.h"),
    windowsCRTPrototype("_initialize_narrow_environment", "int", {}),
    windowsCRTPrototype("_initialize_wide_environment", "int", {}),
    windowsCRTPrototype("_get_initial_narrow_environment", "char **", {}),
    windowsCRTPrototype("_get_initial_wide_environment", "wchar_t **", {},
                        "stddef.h"),
    windowsCRTPrototype("_initialize_onexit_table", "int",
                        {"struct _onexit_table_t *"}, "corecrt_startup.h"),
    windowsCRTPrototype("_register_onexit_function", "int",
                        {"struct _onexit_table_t *", "int (*)(void)"},
                        "corecrt_startup.h"),
    windowsCRTPrototype("_execute_onexit_table", "int",
                        {"struct _onexit_table_t *"}, "corecrt_startup.h"),
    windowsCRTPrototype("_crt_atexit", "int", {"void (*)(void)"}),
    windowsCRTPrototype("_crt_at_quick_exit", "int", {"void (*)(void)"}),
    windowsCRTPrototype("_register_thread_local_exe_atexit_callback", "void",
                        {"_tls_callback_type"}, "process.h"),
    windowsCRTPrototype("_seh_filter_exe", "int",
                        {"unsigned long", "struct _EXCEPTION_POINTERS *"},
                        "excpt.h"),
    windowsCRTPrototype("_seh_filter_dll", "int",
                        {"unsigned long", "struct _EXCEPTION_POINTERS *"},
                        "excpt.h"),
    windowsCRTPrototype("_set_fmode", "int", {"int"}),
    windowsCRTPrototype("_set_new_mode", "int", {"int"}),
    windowsCRTPrototype("_set_invalid_parameter_handler",
                        "_invalid_parameter_handler",
                        {"_invalid_parameter_handler"}, "stdlib.h"),
    windowsCRTPrototype("_configthreadlocale", "int", {"int"}),
    windowsCRTPrototype("_controlfp_s", "int",
                        {"unsigned int *", "unsigned int", "unsigned int"}),
    windowsCRTPrototype("terminate", "void", {}),
    // Universal CRT stdio, which the inline printf and scanf call.
    windowsCRTPrototype("__acrt_iob_func", "FILE *", {"unsigned int"},
                        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfprintf", "int",
        {"uint64_t", "FILE *", "const char *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfprintf_s", "int",
        {"uint64_t", "FILE *", "const char *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfprintf_p", "int",
        {"uint64_t", "FILE *", "const char *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vsprintf", "int",
        {"uint64_t", "char *", "size_t", "const char *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vsprintf_s", "int",
        {"uint64_t", "char *", "size_t", "const char *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vsprintf_p", "int",
        {"uint64_t", "char *", "size_t", "const char *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype("__stdio_common_vsnprintf_s", "int",
                        {"uint64_t", "char *", "size_t", "size_t",
                         "const char *", "_locale_t", "char *"},
                        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfscanf", "int",
        {"uint64_t", "FILE *", "const char *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype("__stdio_common_vsscanf", "int",
                        {"uint64_t", "const char *", "size_t", "const char *",
                         "_locale_t", "char *"},
                        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfwprintf", "int",
        {"uint64_t", "FILE *", "const wchar_t *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfwprintf_s", "int",
        {"uint64_t", "FILE *", "const wchar_t *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfwprintf_p", "int",
        {"uint64_t", "FILE *", "const wchar_t *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype("__stdio_common_vswprintf", "int",
                        {"uint64_t", "wchar_t *", "size_t", "const wchar_t *",
                         "_locale_t", "char *"},
                        "stdio.h"),
    windowsCRTPrototype("__stdio_common_vswprintf_s", "int",
                        {"uint64_t", "wchar_t *", "size_t", "const wchar_t *",
                         "_locale_t", "char *"},
                        "stdio.h"),
    windowsCRTPrototype("__stdio_common_vswprintf_p", "int",
                        {"uint64_t", "wchar_t *", "size_t", "const wchar_t *",
                         "_locale_t", "char *"},
                        "stdio.h"),
    windowsCRTPrototype("__stdio_common_vsnwprintf_s", "int",
                        {"uint64_t", "wchar_t *", "size_t", "size_t",
                         "const wchar_t *", "_locale_t", "char *"},
                        "stdio.h"),
    windowsCRTPrototype(
        "__stdio_common_vfwscanf", "int",
        {"uint64_t", "FILE *", "const wchar_t *", "_locale_t", "char *"},
        "stdio.h"),
    windowsCRTPrototype("__stdio_common_vswscanf", "int",
                        {"uint64_t", "const wchar_t *", "size_t",
                         "const wchar_t *", "_locale_t", "char *"},
                        "stdio.h"),
    // vcruntime exception helpers.
    windowsCRTPrototype("__current_exception", "void **", {}),
    windowsCRTPrototype("__current_exception_context", "void **", {}),
    windowsCRTPrototype("__std_type_info_destroy_list", "void", {"void *"}),
    windowsCRTPrototype("__std_terminate", "void", {}),
    windowsCRTPrototype("__std_exception_copy", "void",
                        {"const void *", "void *"}),
    windowsCRTPrototype("__std_exception_destroy", "void", {"void *"}),
    windowsCRTPrototype("_purecall", "int", {}),
    // kernel32 and ntdll.
    // synchapi.h: these calls have no floating-point return value.
    windowsAPIPrototype("Sleep", "void", {"uint32_t"}),
    windowsAPIPrototype("InitializeCriticalSection", "void", {"void *"}),
    windowsAPIPrototype("EnterCriticalSection", "void", {"void *"}),
    windowsAPIPrototype("LeaveCriticalSection", "void", {"void *"}),
    windowsAPIPrototype("GetCurrentProcess", "void *", {}),
    windowsAPIPrototype("GetCurrentProcessId", "uint32_t", {}),
    windowsAPIPrototype("GetCurrentThreadId", "uint32_t", {}),
    windowsAPIPrototype("GetModuleHandleA", "void *", {"const char *"}),
    windowsAPIPrototype("GetModuleHandleW", "void *", {"const uint16_t *"}),
    windowsAPIPrototype("GetStartupInfoW", "void", {"void *"}),
    windowsAPIPrototype("GetSystemTimeAsFileTime", "void", {"void *"}),
    windowsAPIPrototype("InitializeSListHead", "void", {"void *"}),
    windowsAPIPrototype("IsDebuggerPresent", "int", {}),
    windowsAPIPrototype("QueryPerformanceCounter", "int", {"int64_t *"}),
    windowsAPIPrototype("RtlCaptureContext", "void", {"void *"}),
    // Native exports even on targets with no bundled Windows SDK (ARM32).
    // RtlCopyMemory has a separate entry only in the 64-bit libraries.
    windowsAPIPrototype("RtlMoveMemory", "void",
                        {"void *", "const void *", "size_t"}),
    windowsAPIPrototype("RtlZeroMemory", "void", {"void *", "size_t"}),
    windowsAPIPrototype("RtlLookupFunctionEntry", "void *",
                        {"uint64_t", "uint64_t *", "void *"}),
    windowsAPIPrototype("RtlVirtualUnwind", "void *",
                        {"uint32_t", "uint64_t", "uint64_t", "void *", "void *",
                         "void **", "uint64_t *", "void *"}),
    windowsAPIPrototype("TerminateProcess", "int", {"void *", "unsigned int"}),
    windowsAPIPrototype("IsProcessorFeaturePresent", "int", {"uint32_t"}),
    windowsAPIPrototype("SetUnhandledExceptionFilter", "void *",
                        {"int32_t (WINAPI *)(void *)"}),
    windowsAPIPrototype("UnhandledExceptionFilter", "int32_t", {"void *"}),
    windowsAPIPrototype(
        "RaiseException", "void",
        {"uint32_t", "uint32_t", "uint32_t", "const uintptr_t *"}),
    windowsAPIPrototype("RtlRaiseException", "void", {"void *"}),
    windowsAPIPrototype(
        "RtlUnwindEx", "void",
        {"void *", "void *", "void *", "void *", "void *", "void *"}),
});

/// Whether the runtime routine \p Name returns the address of a variable the
/// runtime keeps for the process or the thread: `errno` is `*_errno()`.
constexpr bool returnsWindowsCRTVariable(std::string_view Name) {
  return Name == "_errno" || Name == "__doserrno" || Name == "__iob_func" ||
         Name.starts_with("__p__");
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_WINDOWSCRT_H

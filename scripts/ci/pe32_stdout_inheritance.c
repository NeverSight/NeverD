/* Observe the first narrow output by an x86 process, before changing its mode. */
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <windows.h>

static unsigned callbacks;

static void __cdecl count_invalid(const wchar_t *expression, const wchar_t *function,
                                  const wchar_t *file, unsigned line, uintptr_t reserved) {
    (void)expression; (void)function; (void)file; (void)line; (void)reserved;
    ++callbacks;
}

static int format_to(FILE *stream, const char *format, ...) {
    va_list args;
    va_start(args, format);
    const int result = __stdio_common_vfprintf(_CRT_INTERNAL_LOCAL_PRINTF_OPTIONS,
                                               stream, format, NULL, args);
    va_end(args);
    return result;
}

static int measure(void) {
    static const char text[] = "Start of exception test\n";
    STARTUPINFOW startup = {0};
    GetStartupInfoW(&startup);
    FILE *out = __acrt_iob_func(1);
    const int fd = _fileno(out);
    _invalid_parameter_handler previous = _set_thread_local_invalid_parameter_handler(count_invalid);
    errno = 0;
    const int result = format_to(out, text);
    const int format_errno = errno;
    const int flushed = fflush(out);
    const int mode = _setmode(fd, _O_BINARY);
    if (mode == -1 || _setmode(fd, mode) == -1) return 4;
    _set_thread_local_invalid_parameter_handler(previous);
    fprintf(stderr, "%d %d %u %d %d %u %lu\n", mode, result, callbacks, format_errno,
            flushed, (unsigned)startup.cbReserved2, GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)));
    return 0;
}

static int launch_win32(const wchar_t *exe) {
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process = {0};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    wchar_t command[2 * MAX_PATH];
    if (swprintf_s(command, _countof(command), L"\"%ls\" child", exe) < 0) return 5;
    if (!CreateProcessW(exe, command, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &process))
        return 6;
    DWORD status = 7;
    if (WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    CloseHandle(process.hThread);
    return (int)status;
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 2 && wcscmp(argv[1], L"child") == 0) return measure();
    if (argc != 3) return 2;
    static const int modes[] = {_O_TEXT, _O_BINARY, _O_U8TEXT, _O_U16TEXT};
    const int index = _wtoi(argv[2]);
    if (index < 0 || index >= (int)_countof(modes) ||
        _setmode(_fileno(stdout), modes[index]) == -1) return 3;
    if (wcscmp(argv[1], L"self") == 0) return measure();
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, _countof(exe));
    if (n == 0 || n >= _countof(exe)) return 8;
    if (wcscmp(argv[1], L"spawn") == 0) {
        const wchar_t *args[] = {exe, L"child", NULL};
        return (int)_wspawnv(_P_WAIT, exe, args);
    }
    if (wcscmp(argv[1], L"win32") == 0) return launch_win32(exe);
    return 2;
}

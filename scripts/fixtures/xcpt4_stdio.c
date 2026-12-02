/* Exercise the ordinary narrow UCRT formatter on the original xcpt4 formats. */
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

struct Shape {
    const char *format;
    int has_integer;
    unsigned short length[4];
};
#include "formats.h"

static int print_with_options(unsigned long long options, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int written = __stdio_common_vfprintf(options, stdout, format, NULL, args);
    va_end(args);
    return written;
}

static int exercise_stream(int buffered) {
    static char storage[512];
    if (setvbuf(stdout, buffered ? storage : NULL, buffered ? _IOFBF : _IONBF,
                buffered ? sizeof(storage) : 0) != 0)
        return 111;
    errno = 0;
    int count = print_with_options(0, shapes[0].format);
    int print_error = ferror(stdout) != 0;
    int print_errno = errno;
    errno = 0;
    int flushed = fflush(stdout);
    int flush_error = ferror(stdout) != 0;
    int flush_errno = errno;
    fprintf(stderr, "stream %d %d %d %d %d %d\n", count, print_error, print_errno,
            flushed, flush_error, flush_errno);
    return 0;
}

int main(int argc, char **argv) {
    static const int samples[] = {0, -17, INT_MAX, INT_MIN};
    static const char *const locales[] = {"C", ".1252", ".932", ".936", ".949", ".950", ".UTF-8"};
    char provider[MAX_PATH];
    HMODULE crt = GetModuleHandleA("ucrtbase.dll");
    DWORD size = crt ? GetModuleFileNameA(crt, provider, sizeof(provider)) : 0;
    if (!size || size >= sizeof(provider) || _setmode(_fileno(stdout), _O_BINARY) < 0)
        return 60;
    fprintf(stderr, "%s\n", provider);
    if (argc == 2) {
        if (strcmp(argv[1], "buffered") == 0)
            return exercise_stream(1);
        if (strcmp(argv[1], "unbuffered") == 0)
            return exercise_stream(0);
        return 112;
    }

    for (size_t loc = 0; loc < _countof(locales); ++loc) {
        if (!setlocale(LC_ALL, locales[loc]))
            return 70 + (int)loc;
        for (unsigned options = 0; options < 64; ++options) {
            for (size_t n = 0; n < _countof(shapes); ++n) {
                for (size_t s = 0; s < _countof(samples); ++s) {
                    int count = shapes[n].has_integer
                        ? print_with_options(options, shapes[n].format, samples[s])
                        : print_with_options(options, shapes[n].format);
                    if (count != shapes[n].length[s])
                        return 90 + (int)loc;
                }
            }
        }
    }
    return fflush(stdout) == 0 ? 0 : 110;
}

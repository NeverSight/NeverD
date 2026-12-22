#ifndef NEVERD_LIBC_LIBCNOWRITE_H
#define NEVERD_LIBC_LIBCNOWRITE_H

#include <string_view>

namespace neverd::libc {

/// Routines of the C library (string.h, wchar.h, strings.h, ctype.h and
/// stdlib.h) that write no memory their caller can read, errno included:
/// each reads its arguments and what they point at, and returns a value.
/// A call of one reads the same wherever it is made among reads of memory,
/// as C evaluates the arguments of a call in no fixed order.
inline constexpr std::string_view kNoWriteRoutines[] = {
    "abs",     "bcmp",        "labs",       "llabs",   "memchr",  "memcmp",
    "memrchr", "rawmemchr",   "strcasecmp", "strchr",  "strcmp",  "strcspn",
    "strlen",  "strncasecmp", "strncmp",    "strnlen", "strpbrk", "strrchr",
    "strspn",  "strstr",      "tolower",    "toupper", "wcschr",  "wcscmp",
    "wcslen",  "wcsncmp",     "wcsnlen",    "wcsrchr", "wmemchr", "wmemcmp",
};

/// Whether \p Name is one of kNoWriteRoutines.
inline bool writesNoMemory(std::string_view Name) {
  for (const std::string_view Routine : kNoWriteRoutines)
    if (Routine == Name)
      return true;
  return false;
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCNOWRITE_H

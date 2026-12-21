#ifndef NEVERD_LIBC_LIBCLIBINTL_H
#define NEVERD_LIBC_LIBCLIBINTL_H

#include "neverd/libc/LibCNames.h"

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

namespace neverd::libc {

/// GNU libintl.h — message translation (glibc, GNU gettext).  The `_()`
/// macro of a translated program calls dcgettext(NULL, msgid, LC_MESSAGES).
inline constexpr std::string_view kLibintlHeader = "libintl.h";

inline constexpr std::array kLibintlFunctions = {
    "bind_textdomain_codeset",
    "bindtextdomain",
    "dcgettext",
    "dcngettext",
    "dgettext",
    "dngettext",
    "gettext",
    "ngettext",
    "textdomain",
    "__dcgettext",
};

inline constexpr auto kLibintlArity = std::to_array<LibCArityEntry>({
    {"gettext", {1, 0}},
    {"dgettext", {2, 0}},
    {"dcgettext", {3, 0}},
    {"ngettext", {3, 0}},
    {"dngettext", {4, 0}},
    {"dcngettext", {5, 0}},
    {"textdomain", {1, 0}},
    {"bindtextdomain", {2, 0}},
    {"bind_textdomain_codeset", {2, 0}},
    {"__dcgettext", {3, 0}},
});

/// The lookups whose result is a translation of a message they are passed,
/// with that message's conversions where it is a format, as GCC's
/// format_arg attribute says of them: by name, the mask of the integer
/// parameter positions, from bit 0, of the messages.
inline constexpr std::pair<std::string_view, uint8_t>
    kLibintlFormatArguments[] = {
        {"gettext", 0b1},      {"dgettext", 0b10}, {"dcgettext", 0b10},
        {"__dcgettext", 0b10}, {"ngettext", 0b11}, {"dngettext", 0b110},
        {"dcngettext", 0b110},
};

/// The mask kLibintlFormatArguments gives the lookup \p Name, or zero for
/// any other routine.
inline uint8_t libintlFormatArguments(std::string_view Name) {
  for (const auto &[Lookup, Messages] : kLibintlFormatArguments)
    if (Lookup == Name)
      return Messages;
  return 0;
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCLIBINTL_H

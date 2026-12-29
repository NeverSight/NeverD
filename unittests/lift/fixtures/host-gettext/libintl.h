//===- libintl.h - C locale for the SysV call fixture ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Hosts without libc gettext use the untranslated messages of the C locale.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TEST_HOST_GETTEXT_LIBINTL_H
#define NEVERD_TEST_HOST_GETTEXT_LIBINTL_H

static inline char *gettext(const char *Message) { return (char *)Message; }

static inline char *ngettext(const char *Singular, const char *Plural,
                             unsigned long Count) {
  return (char *)(Count == 1 ? Singular : Plural);
}

#endif

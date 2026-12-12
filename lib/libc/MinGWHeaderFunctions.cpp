//===- MinGWHeaderFunctions.cpp - Functions mingw-w64 declares ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/libc/MinGWHeaderFunctions.h"

#include "neverd/libc/LibCNames.h"

#include <algorithm>
#include <iterator>

namespace neverd::libc {
namespace {

constexpr std::string_view kMinGWHeaderFunctions[] = {
#define NEVERD_MINGW_HEADER_FUNCTION(NAME) NAME,
#include "neverd/libc/MinGWHeaderFunctions.inc"
#undef NEVERD_MINGW_HEADER_FUNCTION
};
static_assert(std::is_sorted(std::begin(kMinGWHeaderFunctions),
                             std::end(kMinGWHeaderFunctions)),
              "MinGWHeaderFunctions.inc lists its names in order");

} // namespace

bool mingwHeadersDeclare(std::string_view Name) {
  return std::binary_search(std::begin(kMinGWHeaderFunctions),
                            std::end(kMinGWHeaderFunctions), Name);
}

bool windowsHeadersDeclare(std::string_view Name) {
  if (mingwHeadersDeclare(Name))
    return true;
  // The UCRT declares additional startup routines and inline wrappers.
  // A PE can contain out-of-line copies from legacy_stdio_definitions.lib.
  static constexpr std::string_view UCRT[] = {
      "__isa_available_init",
      "__p__commode",
      "_get_startup_argv_mode",
      "_seh_filter_dll",
      "_seh_filter_exe",
      "_swprintf_l",
      "_vfscanf_l",
      "_vfscanf_s_l",
      "_vfwscanf_l",
      "_vfwscanf_s_l",
      "_vscanf_l",
      "_vscanf_s_l",
      "_vsnwscanf_l",
      "_vsnwscanf_s_l",
      "_vsscanf_l",
      "_vsscanf_s_l",
      "_vswprintf_l",
      "_vswscanf_l",
      "_vswscanf_s_l",
      "_vwscanf_l",
      "_vwscanf_s_l",
      "vfscanf_s",
      "vfwscanf_s",
      "vscanf_s",
      "vsscanf_s",
      "vswscanf_s",
      "vwscanf_s",
  };
  static_assert(std::is_sorted(std::begin(UCRT), std::end(UCRT)));
  if (std::binary_search(std::begin(UCRT), std::end(UCRT), Name))
    return true;
  // Match exact declarations, including the secure and positional forms.
  if (!Name.starts_with("__"))
    return false;
  const auto *Prototype = libcPrototype(Name, BinaryFormat::COFF);
  return Prototype && Prototype->Format == BinaryFormat::COFF &&
         Prototype->Header == "stdio.h";
}

} // namespace neverd::libc

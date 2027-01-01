//===- NeverDCAPICSupport.h - NeverD's C support library -----------*- C
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The files of NeverD's C support library, as this build embeds them: what a
/// program built from translated C links with where the C calls into the
/// library, as C that enters landing pads calls neverd_eh_invoke. A unit names
/// the files it needs in its `neverd.support` note.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_C_SUPPORT_H
#define NEVERD_SDK_CAPI_C_SUPPORT_H

#include "neverd/sdk/NeverDCAPISession.h"

#ifdef __cplusplus
extern "C" {
#endif

/// The text of the support library's file \p Name, one a `neverd.support`
/// note names: `neverd_eh.h`, the interface; `neverd_eh_itanium.cpp`, the
/// personality, built against the program's C++ runtime; the trampolines
/// `neverd_eh_x86_64.S`, `neverd_eh_aarch64.S`, `neverd_eh_i386.S`,
/// `neverd_eh_arm.S` and, for MinGW-w64 on x64 Windows,
/// `neverd_eh_mingw_x86_64.S`; for Microsoft C++ tables
/// on Windows, `neverd_eh_msvc.h`, `neverd_eh_msvc.c` and the target's
/// `neverd_eh_msvc_x86_64.S`, `neverd_eh_msvc_aarch64.S` or
/// `neverd_eh_msvc_arm.S`. Go uses
/// `neverd_go.h` and `neverd_go.c`; and for AArch64 result storage in X8,
/// `neverd_abi.h` and `neverd_abi_aarch64.S`. Release the owned text with
/// neverd_free_string(). NULL for another name.
NEVERD_API const char *neverd_c_support_file(const char *Name);

#ifdef __cplusplus
}
#endif

#endif // NEVERD_SDK_CAPI_C_SUPPORT_H

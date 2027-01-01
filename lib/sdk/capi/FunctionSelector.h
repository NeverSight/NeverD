//===- FunctionSelector.h - CLI function addresses ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_FUNCTIONSELECTOR_H
#define NEVERD_LIB_SDK_CAPI_FUNCTIONSELECTOR_H

#include "neverd/sdk/NeverDCAPITypes.h"

/// Resolve a command-line function pointer to a known entry in the loaded
/// image. Leave other addresses alone, including requests inside a function.
/// This does not change the address convention of the public SDK.
extern "C" NEVERD_API neverd_va_t nd_cli_function_address(neverd_session_t Sess,
                                                          neverd_va_t Address);

#endif

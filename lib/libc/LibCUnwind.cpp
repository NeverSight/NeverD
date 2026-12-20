//===- LibCUnwind.cpp - Calls an exception can leave ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The routines a call can unwind out of, from what declares them: C library
/// headers declare their routines nothrow unless the routine calls a function
/// it is given, and the Itanium C++ ABI says which of its runtime's routines
/// throw.
//===----------------------------------------------------------------------===//
#include "neverd/libc/LibCUnwind.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionFunction.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"

namespace neverd::libc {

namespace {

/// The parameters a C library routine of the function-pointer table can
/// take a function in (LibCFunctionPointerParams.inc).
constexpr unsigned MaxRoutineParameters = 8;

/// The routines of the C++ runtime and the unwinder that the Itanium C++ ABI
/// and the C++ standard make noexcept, without their leading underscores:
/// operator delete in each form, and std::terminate.
bool isNoexceptRuntimeRoutine(llvm::StringRef Name) {
  static const llvm::StringSet<> Routines = {
      "cxa_allocate_exception",
      "cxa_free_exception",
      "cxa_begin_catch",
      "cxa_get_exception_ptr",
      "cxa_current_exception_type",
      "cxa_call_terminate",
      "clang_call_terminate",
      "cxa_guard_release",
      "cxa_guard_abort",
      "cxa_pure_virtual",
      "cxa_deleted_virtual",
      "cxa_get_globals",
      "cxa_get_globals_fast",
      "cxa_demangle",
      "dynamic_cast",
      "Unwind_DeleteException",
      "Unwind_GetIP",
      "Unwind_GetIPInfo",
      "Unwind_GetCFA",
      "Unwind_GetGR",
      "Unwind_SetGR",
      "Unwind_SetIP",
      "Unwind_GetLanguageSpecificData",
      "Unwind_GetRegionStart",
      "Unwind_FindEnclosingFunction",
      "ZSt9terminatev",
      "ZdlPv",
      "ZdaPv",
      "ZdlPvm",
      "ZdaPvm",
      "ZdlPvj",
      "ZdaPvj",
      "ZdlPvSt11align_val_t",
      "ZdaPvSt11align_val_t",
      "ZdlPvmSt11align_val_t",
      "ZdaPvmSt11align_val_t",
      "ZdlPvjSt11align_val_t",
      "ZdaPvjSt11align_val_t",
      "ZdlPvRKSt9nothrow_t",
      "ZdaPvRKSt9nothrow_t",
      "ZdlPvSt11align_val_tRKSt9nothrow_t",
      "ZdaPvSt11align_val_tRKSt9nothrow_t",
  };
  return Routines.contains(Name);
}

/// The routines that raise or resume an exception, may throw one, or unwind
/// the thread by force, without their leading underscores. The C library's
/// prototype table holds the C++ runtime's entry points too.
bool isUnwindingRoutine(llvm::StringRef Name) {
  static const llvm::StringSet<> Routines = {
      "cxa_throw",
      "cxa_rethrow",
      "cxa_end_cleanup",
      "cxa_end_catch",
      "cxa_call_unexpected",
      "cxa_bad_cast",
      "cxa_bad_typeid",
      "cxa_throw_bad_array_new_length",
      "cxa_guard_acquire",
      "Unwind_Resume",
      "Unwind_Resume_or_Rethrow",
      "Unwind_RaiseException",
      "Unwind_ForcedUnwind",
      "Unwind_Backtrace",
      "pthread_exit",
      // A nonzero execute argument calls the cleanup handler saved by push.
      "pthread_cleanup_pop",
      "thrd_exit",
  };
  return Routines.contains(Name);
}

} // namespace

bool externalRoutineMayUnwind(std::string_view Name, BinaryFormat Format) {
  const llvm::StringRef Bare = stripLeadingUnderscores(Name);
  if (Bare.empty() || isUnwindingRoutine(Bare))
    return true;
  if (isNoexceptRuntimeRoutine(Bare))
    return false;
  // A C library routine its header declares, unless it calls a function it
  // is given, as qsort calls its comparison: that function may throw.
  if (isKnownFunction(Bare)) {
    for (unsigned I = 0; I < MaxRoutineParameters; ++I)
      if (functionPointerParameter(Bare, I, LibCVariant::GNU))
        return true;
    return false;
  }
  // One of the C runtime's other routines: a startup, fortified or Windows
  // routine, as its prototype states it.
  const LibCPrototype *Prototype = libcPrototype(Name, Format);
  if (!Prototype && Bare != llvm::StringRef(Name))
    Prototype = libcPrototype(Bare, Format);
  if (!Prototype)
    return true;
  for (uint8_t I = 0; I < Prototype->ParamCount; ++I)
    if (Prototype->Params[I].find("(*") != std::string_view::npos)
      return true;
  return false;
}

bool callsOutsideTableTerminate(const ExceptionFunction &EH) {
  return terminatesOutsideCallSiteTable(EH.Personality) && EH.Itanium &&
         EH.Itanium->ParseStatus == ExceptionParseStatus::Complete &&
         EH.Itanium->IsCallSiteAddressForm && EH.Itanium->CallSites.empty();
}

bool imageCallMayUnwind(const BinaryImage &Image, va_t Entry) {
  if (const Import *Stub = Image.findImportStubAt(Entry))
    return Stub->Name.empty() ||
           externalRoutineMayUnwind(Stub->Name, Image.Format);
  const ExceptionInfo &Unwind = Image.ExceptionMetadata;
  // An image that records no unwind information at all says nothing.
  if (Unwind.Functions.empty())
    return true;
  const ExceptionFunction *Record = Unwind.findFunctionEntry(Entry);
  if (!Record)
    return false;
  // A noexcept function as GCC builds it: no call of it may unwind on.
  return !callsOutsideTableTerminate(*Record);
}

} // namespace neverd::libc

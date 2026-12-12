//===- neverd_eh_itanium.cpp - The personality of neverd_eh_invoke --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// neverd_eh_personality is the personality routine of neverd_eh_invoke's
// frame. It asks of the pad that frame was given what the program's own
// personality asks of a landing pad's action chain, with the same answers,
// so that search and cleanup run as they would through the original frame:
// the first clause that takes the exception takes it in the search phase,
// with the catch object it adjusts left where __cxa_begin_catch finds it,
// and a pad with only a cleanup is entered in the cleanup phase alone. A call
// the original call-site table leaves out (NEVERD_EH_TERMINATE) ends the
// program where the runtime does: libstdc++ after the frames below it unwind,
// libc++abi as soon as its search reaches it.
//
// Pads of __gcc_personality_v0, which only clean up, and of
// rust_eh_personality, whose catch and filter take every exception, a filter
// no forced unwind (std's gcc.rs: the first action decides, and the selector
// is 0), are entered as those routines enter them. Two profiles of
// __gxx_personality_v0 are implemented, chosen by the C++ library this file is
// built against, which must be the one the program runs on:
//
// - libstdc++ (eh_personality.cc): a typed catch takes a C++ exception its
//   type_info::__do_catch accepts, after the pointer a thrown pointer holds
//   is read; a catch of any exception takes every exception, a foreign one
//   and a forced unwind too; and a typed catch sees a forced unwind as
//   abi::__forced_unwind and a foreign exception as abi::__foreign_exception.
// - libc++abi (cxa_personality.cpp): a typed catch takes a C++ exception its
//   type_info's can_catch accepts, given the thrown object, and nothing
//   else; a catch of any exception takes every exception.
//
//===----------------------------------------------------------------------===//

#include "neverd_eh.h"

#include <cstdint>
#include <cstdlib>
#include <cxxabi.h>
#include <exception>
#include <typeinfo>
#include <unwind.h>

#if !defined(__GLIBCXX__) && !defined(_LIBCPP_VERSION)
#error "neverd_eh_itanium.cpp needs libstdc++ or libc++ with libc++abi"
#endif

namespace {

// libstdc++'s __cxa_exception (unwind-cxx.h), which the Itanium C++ ABI
// lays out backwards from its unwind header: the thrown object follows it.
struct CxaException {
  std::type_info *exceptionType;
  void (*exceptionDestructor)(void *);
  void (*unexpectedHandler)();
  void (*terminateHandler)();
  CxaException *nextException;
  int handlerCount;
  int handlerSwitchValue;
  const unsigned char *actionRecord;
  const unsigned char *languageSpecificData;
  // libstdc++ spells it _Unwind_Ptr, which the unwind.h of Apple's
  // libunwind does not declare; libc++abi's void * is as wide.
  void *catchTemp;
  void *adjustedPtr;
  _Unwind_Exception unwindHeader;
};

// The runtime's exception classes: "GNUCC++\0" or "CLNGC++\0", and with a
// last byte of 1 for std::rethrow_exception's dependent exceptions.
#if defined(__GLIBCXX__)
constexpr uint64_t PrimaryClass = 0x474e5543432b2b00ULL;
#else
constexpr uint64_t PrimaryClass = 0x434c4e47432b2b00ULL;
#endif
constexpr uint64_t DependentClass = PrimaryClass | 1;

bool isCxxClass(uint64_t Class) {
  return Class == PrimaryClass || Class == DependentClass;
}

CxaException *headerOf(_Unwind_Exception *Exception) {
  return reinterpret_cast<CxaException *>(Exception + 1) - 1;
}

// The thrown object: a dependent exception's primary exception keeps it,
// at the place of exceptionType in libstdc++, and on LP64 targets right
// before it in libc++abi.
void *objectOf(uint64_t Class, _Unwind_Exception *Exception) {
  if (Class != DependentClass)
    return Exception + 1;
  void **Type = reinterpret_cast<void **>(&headerOf(Exception)->exceptionType);
#if defined(__GLIBCXX__) || !defined(__LP64__)
  return *Type;
#else
  return Type[-1];
#endif
}

// The register neverd_eh_invoke keeps the pad in, by its DWARF number.
#if defined(__x86_64__)
constexpr int PadRegister = 3; // RBX
#elif defined(__aarch64__)
constexpr int PadRegister = 19; // X19
#else
#error "neverd_eh_invoke has no implementation for this target"
#endif

// The protected call and landing of neverd_eh_invoke, relative to the
// record that holds them.
struct InvokeRecord {
  int32_t Begin, End, Landing;
};

uintptr_t at(const InvokeRecord *Record, int32_t Offset) {
  return reinterpret_cast<uintptr_t>(Record) + static_cast<intptr_t>(Offset);
}

#if defined(__GLIBCXX__)
// As get_adjusted_ptr: a thrown pointer is matched, and delivered, by the
// pointer it holds.
bool adjusted(const std::type_info *Catch, const std::type_info *Thrown,
              void **Object) {
  void *Pointer = *Object;
  if (Thrown->__is_pointer_p())
    Pointer = *static_cast<void **>(Pointer);
  if (!Catch->__do_catch(Thrown, &Pointer, 1))
    return false;
  *Object = Pointer;
  return true;
}
#else
// As scan_eh_tab: the catch type's can_catch, the fifth entry of the vtable
// of libc++abi's __shim_type_info (after the two destructors and two
// placeholders), adjusts the thrown object, and reads a thrown pointer.
bool adjusted(const std::type_info *Catch, const std::type_info *Thrown,
              void **Object) {
  using CanCatch =
      bool (*)(const std::type_info *, const std::type_info *, void *&);
  const auto *Table = *reinterpret_cast<const CanCatch *const *>(Catch);
  void *Pointer = *Object;
  if (!Table[4](Catch, Thrown, Pointer))
    return false;
  *Object = Pointer;
  return true;
}
#endif

// The clause of Pad that takes the exception, as the action chain walk of
// __gxx_personality_v0 finds it; Object becomes the catch object.
const neverd_eh_clause *take(const neverd_eh_pad *Pad, _Unwind_Action Actions,
                             uint64_t Class, _Unwind_Exception *Exception,
                             void **Object) {
  const std::type_info *Thrown = nullptr;
  *Object = nullptr;
  if (Actions & _UA_FORCE_UNWIND) {
#if defined(__GLIBCXX__)
    Thrown = &typeid(abi::__forced_unwind);
#endif
  } else if (!isCxxClass(Class)) {
#if defined(__GLIBCXX__)
    Thrown = &typeid(abi::__foreign_exception);
#endif
  } else {
    *Object = objectOf(Class, Exception);
    Thrown = (static_cast<CxaException *>(*Object) - 1)->exceptionType;
  }
  for (intptr_t I = 0; I < Pad->count; ++I) {
    const neverd_eh_clause &Clause = Pad->clauses[I];
    // The end of the program takes every exception, a forced unwind and a
    // foreign one too.
    if (Clause.kind == NEVERD_EH_TERMINATE && Pad->count == 1 && !Pad->cleanup)
      return &Clause;
    if (Clause.kind != NEVERD_EH_CATCH)
      std::abort();
    if (!Clause.type)
      return &Clause;
    if (Thrown && adjusted(static_cast<const std::type_info *>(Clause.type),
                           Thrown, Object))
      return &Clause;
  }
  return nullptr;
}

// How the C++ runtime ends the program at a call its call-site table leaves
// out (eh_personality.cc's __cxa_call_terminate, cxa_personality.cpp's
// call_terminate): a C++ exception is caught, and the terminate handler in
// effect when it was thrown runs. libstdc++ ends a forced unwind and a
// foreign exception by std::terminate alone.
[[noreturn]] void endProgram(_Unwind_Action Actions, uint64_t Class,
                             _Unwind_Exception *Exception) {
#if defined(__GLIBCXX__)
  if ((Actions & _UA_FORCE_UNWIND) || !isCxxClass(Class))
    std::terminate();
#else
  (void)Actions;
#endif
  abi::__cxa_begin_catch(Exception);
  if (isCxxClass(Class))
    if (void (*Handler)() = headerOf(Exception)->terminateHandler) {
      // As __terminate: a handler that returns or throws ends in abort.
      try {
        Handler();
      } catch (...) {
      }
      std::abort();
    }
  std::terminate();
}

} // namespace

extern "C" _Unwind_Reason_Code
neverd_eh_personality(int Version, _Unwind_Action Actions, uint64_t Class,
                      _Unwind_Exception *Exception, _Unwind_Context *Context) {
  if (Version != 1 || !Exception || !Context)
    return _URC_FATAL_PHASE1_ERROR;
  const auto *Record = static_cast<const InvokeRecord *>(
      reinterpret_cast<const void *>(_Unwind_GetLanguageSpecificData(Context)));
  int BeforeInstruction = 0;
  uintptr_t IP = _Unwind_GetIPInfo(Context, &BeforeInstruction);
  if (!BeforeInstruction)
    --IP;
  if (!Record || IP < at(Record, Record->Begin) ||
      IP >= at(Record, Record->End))
    return _URC_CONTINUE_UNWIND;
  const auto *Pad = reinterpret_cast<const neverd_eh_pad *>(
      _Unwind_GetGR(Context, PadRegister));
  // __gcc_personality_v0 takes no exception in the search phase and enters
  // each pad as a cleanup, as a pad with no clause is entered.
  // rust_eh_personality's catch takes every exception, as a catch of any
  // exception does, and leaves the C++ runtime's fields alone.
  // A Rust filter, which guards a cleanup's own calls, lets a forced unwind
  // pass in the cleanup phase.
  const bool Rust = Pad && Pad->personality == NEVERD_EH_RUST_PERSONALITY;
  if (!Pad ||
      !(Pad->personality == NEVERD_EH_GXX_PERSONALITY_V0 ||
        (Pad->personality == NEVERD_EH_GCC_PERSONALITY_V0 && !Pad->count) ||
        (Rust && Pad->count <= 1 && !(Pad->count && Pad->cleanup) &&
         (!Pad->count || (!Pad->clauses[0].type &&
                          (Pad->clauses[0].kind == NEVERD_EH_CATCH ||
                           Pad->clauses[0].kind == NEVERD_EH_FILTER))))))
    std::abort();

  void *Object = nullptr;
  const neverd_eh_clause *Taken =
      Rust ? (Pad->count && !(Pad->clauses[0].kind == NEVERD_EH_FILTER &&
                              (Actions & _UA_FORCE_UNWIND))
                  ? &Pad->clauses[0]
                  : nullptr)
           : take(Pad, Actions, Class, Exception, &Object);
  if (Taken && Taken->kind == NEVERD_EH_TERMINATE) {
#if defined(__GLIBCXX__)
    // libstdc++ takes the end of the program for a handler, and unwinds the
    // frames below this one before it ends it here.
    if (Actions & _UA_SEARCH_PHASE) {
      if (isCxxClass(Class))
        headerOf(Exception)->adjustedPtr = Object;
      return _URC_HANDLER_FOUND;
    }
#endif
    // libc++abi ends it as soon as its search reaches the call.
    endProgram(Actions, Class, Exception);
  }
  if (Actions & _UA_SEARCH_PHASE) {
    if (!Taken)
      return _URC_CONTINUE_UNWIND;
    // What __cxa_begin_catch returns.
    if (isCxxClass(Class) && !Rust)
      headerOf(Exception)->adjustedPtr = Object;
    return _URC_HANDLER_FOUND;
  }
  intptr_t Selector = 0;
  if (Taken)
    Selector = Taken->selector;
  else if (!Pad->cleanup)
    return _URC_CONTINUE_UNWIND;
  _Unwind_SetGR(Context, __builtin_eh_return_data_regno(0),
                reinterpret_cast<uintptr_t>(Exception));
  _Unwind_SetGR(Context, __builtin_eh_return_data_regno(1),
                static_cast<uintptr_t>(Selector));
  _Unwind_SetIP(Context, at(Record, Record->Landing));
  return _URC_INSTALL_CONTEXT;
}

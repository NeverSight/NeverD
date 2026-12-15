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
// On 32-bit ARM, the unwinder of ARM's exception handling ABI (EHABI) calls
// the personality with its own state and leaves it to unwind its frame where
// it takes nothing; the search's answer travels in the exception's barrier
// cache, where __cxa_begin_catch finds the catch object, and a C++ cleanup
// is entered after __cxa_begin_cleanup, as the C++ runtimes' personalities
// do there.
//
// On x64 Windows, GCC's SEH-based unwinder (MinGW-w64's
// __gxx_personality_seh0, rust_eh_personality on windows-gnu) asks
// neverd_eh_seh_handler, the language handler of neverd_eh_invoke's frame,
// which hands the dispatch to libgcc's _GCC_specific_handler with this
// personality, as the program's own handler does with its own.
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
#if defined(__SEH__)
#include <windows.h>
#endif

#include <cstdint>
#include <cstdlib>
#include <cxxabi.h>
#include <exception>
#include <typeinfo>
#include <unwind.h>

#if !defined(__GLIBCXX__) && !defined(_LIBCPP_VERSION)
#error "neverd_eh_itanium.cpp needs libstdc++ or libc++ with libc++abi"
#endif

// ARM's EHABI unwinder, as unwind.h selects it.
#if defined(__arm__) && !defined(__USING_SJLJ_EXCEPTIONS__) &&                 \
    !defined(__ARM_DWARF_EH__) && !defined(__SEH__)
#define NEVERD_EH_ARM_EHABI 1
// What the unwinder exports for a personality to unwind its own frame, and
// libstdc++ for a C++ cleanup's propagation (unwind-arm-common.h,
// eh_arm.cc), which no header of clang's declares.
extern "C" _Unwind_Reason_Code __gnu_unwind_frame(_Unwind_Control_Block *,
                                                  _Unwind_Context *);
#if defined(__GLIBCXX__)
extern "C" bool __cxa_begin_cleanup(_Unwind_Control_Block *);
#endif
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
#if defined(NEVERD_EH_ARM_EHABI)
  // EHABI keeps what the search found in the exception's barrier cache,
  // and here the cleanups that propagate it.
  CxaException *nextPropagatingException;
  int propagationCount;
#else
  int handlerSwitchValue;
  const unsigned char *actionRecord;
  const unsigned char *languageSpecificData;
  // libstdc++ spells it _Unwind_Ptr, which the unwind.h of Apple's
  // libunwind does not declare; libc++abi's void * is as wide.
  void *catchTemp;
  void *adjustedPtr;
#if defined(_LIBCPP_VERSION) && !defined(__LP64__)
  // libc++abi counts the references of a 32-bit target's exception here.
  size_t referenceCount;
#endif
#endif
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

#if defined(NEVERD_EH_ARM_EHABI)
// The exception's class, as the class constants spell it: EHABI's control
// block holds its eight characters in order.
uint64_t classOf(const _Unwind_Exception *Exception) {
  const auto *Bytes =
      reinterpret_cast<const unsigned char *>(&Exception->exception_class);
  uint64_t Class = 0;
  for (int I = 0; I < 8; ++I)
    Class = Class << 8 | Bytes[I];
  return Class;
}
#endif

// Leaves the catch object where __cxa_begin_catch finds it.
void keepCatchObject(_Unwind_Exception *Exception, void *Object) {
#if defined(NEVERD_EH_ARM_EHABI)
  Exception->barrier_cache.bitpattern[0] =
      static_cast<uint32_t>(reinterpret_cast<uintptr_t>(Object));
#else
  headerOf(Exception)->adjustedPtr = Object;
#endif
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

// The register neverd_eh_invoke keeps the pad in, by its DWARF number. On
// x64 Windows the unwinder hands the personality no register but the two it
// delivers, nor a frame address that stays the same from the search to the
// unwind: the frame's language handler reads the pad from the frame, where
// above the establisher frame neverd_eh_invoke keeps it (the home slot of
// R8, the register it came in), for the personality it calls to take.
#if defined(__x86_64__) && defined(__SEH__)
constexpr uintptr_t PadSlot = 80;
thread_local const neverd_eh_pad *HandledPad = nullptr;
#elif defined(__x86_64__)
constexpr int PadRegister = 3; // RBX
#elif defined(__i386__)
constexpr int PadRegister = 3; // EBX
#elif defined(__aarch64__)
constexpr int PadRegister = 19; // X19
#elif defined(NEVERD_EH_ARM_EHABI)
constexpr int PadRegister = 4; // R4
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

namespace {

// What the personality answers at neverd_eh_invoke's frame.
enum class Answer {
  // Its pad takes nothing: the exception passes the frame.
  Pass,
  // The search found the pad's handler.
  Found,
  // The landing is installed, with the exception and the selector, to run
  // a catch or a cleanup.
  Catch,
  Cleanup,
};

// The answer of \p Pad's rules for an exception at the frame whose landing
// is \p Landing, in the phase \p Actions says.
Answer answer(const neverd_eh_pad *Pad, _Unwind_Action Actions, uint64_t Class,
              _Unwind_Exception *Exception, _Unwind_Context *Context,
              uintptr_t Landing) {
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
        keepCatchObject(Exception, Object);
      return Answer::Found;
    }
#endif
    // libc++abi ends it as soon as its search reaches the call.
    endProgram(Actions, Class, Exception);
  }
  if (Actions & _UA_SEARCH_PHASE) {
    if (!Taken)
      return Answer::Pass;
    // What __cxa_begin_catch returns.
    if (isCxxClass(Class) && !Rust)
      keepCatchObject(Exception, Object);
    return Answer::Found;
  }
  intptr_t Selector = 0;
  if (Taken)
    Selector = Taken->selector;
  else if (!Pad->cleanup)
    return Answer::Pass;
  _Unwind_SetGR(Context, __builtin_eh_return_data_regno(0),
                reinterpret_cast<uintptr_t>(Exception));
  _Unwind_SetGR(Context, __builtin_eh_return_data_regno(1),
                static_cast<uintptr_t>(Selector));
  _Unwind_SetIP(Context, Landing);
  return Taken ? Answer::Catch : Answer::Cleanup;
}

// The record of the frame \p Context unwinds, where the instruction the
// frame's call returns to, \p ReturnAddress, follows the protected call.
const InvokeRecord *recordAt(_Unwind_Context *Context,
                             uintptr_t ReturnAddress) {
  const auto *Record = static_cast<const InvokeRecord *>(
      reinterpret_cast<const void *>(_Unwind_GetLanguageSpecificData(Context)));
  const uintptr_t IP = ReturnAddress - 1;
  if (!Record || IP < at(Record, Record->Begin) ||
      IP >= at(Record, Record->End))
    return nullptr;
  return Record;
}

} // namespace

#if defined(NEVERD_EH_ARM_EHABI)
extern "C" _Unwind_Reason_Code
neverd_eh_personality(_Unwind_State State, _Unwind_Exception *Exception,
                      _Unwind_Context *Context) {
  // A frame the exception passes is unwound by its personality.
  const auto Pass = [&] {
    return __gnu_unwind_frame(Exception, Context) == _URC_OK
               ? _URC_CONTINUE_UNWIND
               : _URC_FAILURE;
  };
  // unwind.h's _Unwind_Action may be an enumeration.
  int Actions = 0;
  switch (State & _US_ACTION_MASK) {
  case _US_VIRTUAL_UNWIND_FRAME:
    // A forced unwind searches for no handler.
    if (State & _US_FORCE_UNWIND)
      return Pass();
    Actions = _UA_SEARCH_PHASE;
    break;
  case _US_UNWIND_FRAME_STARTING:
    // The frame whose stack pointer the search kept took the exception.
    Actions = _UA_CLEANUP_PHASE;
    if (!(State & _US_FORCE_UNWIND) &&
        Exception->barrier_cache.sp == _Unwind_GetGR(Context, 13))
      Actions |= _UA_HANDLER_FRAME;
    break;
  case _US_UNWIND_FRAME_RESUME:
    return Pass();
  default:
    std::abort();
  }
  if (State & _US_FORCE_UNWIND)
    Actions |= _UA_FORCE_UNWIND;
  // _Unwind_GetLanguageSpecificData reads the control block from R12.
  _Unwind_SetGR(Context, 12, reinterpret_cast<uintptr_t>(Exception));
  const InvokeRecord *Record = recordAt(Context, _Unwind_GetIP(Context));
  if (!Record)
    return Pass();
  const auto *Pad = reinterpret_cast<const neverd_eh_pad *>(
      _Unwind_GetGR(Context, PadRegister));
  switch (answer(Pad, static_cast<_Unwind_Action>(Actions), classOf(Exception),
                 Exception, Context, at(Record, Record->Landing))) {
  case Answer::Pass:
    return Pass();
  case Answer::Found:
    Exception->barrier_cache.sp = _Unwind_GetGR(Context, 13);
    return _URC_HANDLER_FOUND;
  case Answer::Cleanup:
    if (Pad->personality == NEVERD_EH_GXX_PERSONALITY_V0)
#if defined(__GLIBCXX__)
      __cxa_begin_cleanup(Exception);
#else
      abi::__cxa_begin_cleanup(Exception);
#endif
    return _URC_INSTALL_CONTEXT;
  case Answer::Catch:
    return _URC_INSTALL_CONTEXT;
  }
  std::abort();
}
#else
extern "C" _Unwind_Reason_Code
neverd_eh_personality(int Version, _Unwind_Action Actions, uint64_t Class,
                      _Unwind_Exception *Exception, _Unwind_Context *Context) {
  if (Version != 1 || !Exception || !Context)
    return _URC_FATAL_PHASE1_ERROR;
  int BeforeInstruction = 0;
  uintptr_t ReturnAddress = _Unwind_GetIPInfo(Context, &BeforeInstruction);
  if (BeforeInstruction)
    ++ReturnAddress;
  const InvokeRecord *Record = recordAt(Context, ReturnAddress);
  if (!Record)
    return _URC_CONTINUE_UNWIND;
#if defined(__SEH__)
  const neverd_eh_pad *Pad = HandledPad;
#else
  const auto *Pad = reinterpret_cast<const neverd_eh_pad *>(
      _Unwind_GetGR(Context, PadRegister));
#endif
  switch (answer(Pad, Actions, Class, Exception, Context,
                 at(Record, Record->Landing))) {
  case Answer::Pass:
    return _URC_CONTINUE_UNWIND;
  case Answer::Found:
    return _URC_HANDLER_FOUND;
  case Answer::Catch:
  case Answer::Cleanup:
    return _URC_INSTALL_CONTEXT;
  }
  std::abort();
}
#endif

#if defined(__SEH__)
// libgcc's bridge from a Windows exception dispatch to a GCC personality's
// two phases (unwind-seh.c), which GCC's unwind.h declares.
extern "C" EXCEPTION_DISPOSITION _GCC_specific_handler(PEXCEPTION_RECORD,
                                                       void *, PCONTEXT,
                                                       PDISPATCHER_CONTEXT,
                                                       _Unwind_Personality_Fn);

// The language handler of neverd_eh_invoke's frame, whose establisher frame
// is Frame. The personality runs within the call, if at all.
extern "C" EXCEPTION_DISPOSITION
neverd_eh_seh_handler(PEXCEPTION_RECORD Record, void *Frame, PCONTEXT Context,
                      PDISPATCHER_CONTEXT Dispatch) {
  HandledPad = *reinterpret_cast<const neverd_eh_pad *const *>(
      static_cast<char *>(Frame) + PadSlot);
  const EXCEPTION_DISPOSITION Disposition = _GCC_specific_handler(
      Record, Frame, Context, Dispatch, neverd_eh_personality);
  HandledPad = nullptr;
  return Disposition;
}
#endif

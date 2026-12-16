/*===- neverd_eh_msvc.c - The frame of neverd_eh_msvc_invoke -------------===*
 *
 * NeverD Decompiler
 *
 *===----------------------------------------------------------------------===*
 *
 * neverd_eh_msvc_frame_handler is the language handler of
 * neverd_eh_msvc_enter's frame on Windows x64 and ARM64. In the search it
 * asks the translated function's try blocks about a C++ exception as
 * __CxxFrameHandler3 asks the original's (TypeMatch), and when a catch takes
 * it, builds the catch object as __BuildCatchObject does, then hands the
 * exception to __CxxFrameHandler3 with the trampoline's own FuncInfo: one try
 * around the call with a catch of anything. The runtime then does what it does
 * for any catch: it unwinds the frames below, keeps the exception current
 * while the catch runs, and resumes past it. The trampoline's catch funclet,
 * neverd_eh_msvc_catch, runs the translated catch block. Unwinding through
 * the frame runs the function's unwind actions from the frame's state.
 *
 * Microsoft's x64 runtime reports a matched exception as caught while it
 * copies the catch parameter. Wine's built-in vcruntime counts the throw
 * during that copy. Builds linked to the latter select its counting rule.
 *
 *===----------------------------------------------------------------------===*/
#include "neverd_eh_msvc.h"

/* The records of winnt.h this handler reads. */
typedef unsigned long neverd_dword;
typedef struct neverd_exception_record {
  neverd_dword ExceptionCode, ExceptionFlags;
  struct neverd_exception_record *ExceptionRecord;
  void *ExceptionAddress;
  neverd_dword NumberParameters;
  uint64_t ExceptionInformation[15];
} neverd_exception_record;
typedef struct {
  neverd_dword BeginAddress, EndAddress, UnwindData;
} neverd_runtime_function;
typedef struct {
  uint64_t ControlPc, ImageBase;
  neverd_runtime_function *FunctionEntry;
  uint64_t EstablisherFrame, TargetIp;
  void *ContextRecord, *LanguageHandler, *HandlerData, *HistoryTable;
  neverd_dword ScopeIndex, Fill0;
#if defined(_M_ARM64) || defined(__aarch64__)
  void *NonVolatileRegisters;
#endif
} neverd_dispatcher_context;

enum {
  NeverdUnwinding = 0x2,
  NeverdExitUnwind = 0x4,
  NeverdTargetUnwind = 0x20
};
enum { NeverdContinueSearch = 1 };

int __CxxFrameHandler3(neverd_exception_record *, void *, void *,
                       neverd_dispatcher_context *);
#if defined(NEVERD_EH_MSVC_WINE_BUILTIN_CRT)
int *__processing_throw(void);
#endif
extern const neverd_dword neverd_eh_msvc_funcinfo;
void neverd_eh_msvc_caught(void);

/* The throw records of ehdata.h, image-relative on x64. */
typedef struct {
  int mdisp, pdisp, vdisp;
} neverd_pmd;
typedef struct {
  unsigned properties;
  int pType;
  neverd_pmd thisDisplacement;
  int sizeOrOffset;
  int copyFunction;
} neverd_catchable_type;
typedef struct {
  int nCatchableTypes;
  int arrayOfCatchableTypes[];
} neverd_catchable_type_array;
typedef struct {
  unsigned attributes;
  int pmfnUnwind;
  int pForwardCompat;
  int pCatchableTypeArray;
} neverd_throw_info;
typedef struct {
  const void *pVFTable;
  void *spare;
  char name[];
} neverd_type_descriptor;
enum { CTIsSimpleType = 1, CTByReferenceOnly = 2, CTHasVirtualBase = 4 };
enum { TIIsConst = 1, TIIsVolatile = 2, TIIsUnaligned = 4 };

/* The trampoline's frame (neverd_eh_msvc_x86_64.S). */
enum {
  SlotFunction = 32,
  SlotState = 40,
  SlotContinuation = 56,
  SlotFrame = 64,
  SlotActiveTry = 72,
  SlotTry = 80,
  SlotHandler = 88,
  SlotFloor = 96,
  SlotGuard = 104,
};
#define NEVERD_SLOT(Frame, Offset) (*(intptr_t *)((char *)(Frame) + (Offset)))

static const neverd_eh_msvc_function *functionOf(void *Frame) {
  return (const neverd_eh_msvc_function *)NEVERD_SLOT(Frame, SlotFunction);
}

static char *parentOf(void *Frame) {
  return (char *)NEVERD_SLOT(Frame, SlotFrame);
}

/* The call to enter holds this record live throughout search and unwind.
   The original prologue stores the encoded word in the translated frame. */
typedef struct {
  const void *cookie;
  intptr_t slot_offset, frame_offset;
} neverd_msvc_guard;

int neverd_eh_msvc_enter(void (*thunk)(void *), void *context,
                         const neverd_eh_msvc_function *function,
                         intptr_t state, intptr_t floor, void *frame,
                         uintptr_t *continuation,
                         const neverd_msvc_guard *guard);

int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation) {
  return neverd_eh_msvc_enter(thunk, context, function, state, floor, frame,
                              continuation, 0);
}

#if defined(_M_X64) || defined(__x86_64__)
int neverd_eh_msvc_invoke_gs(void (*thunk)(void *), void *context,
                             const neverd_eh_msvc_function *function,
                             intptr_t state, intptr_t floor, void *frame,
                             uintptr_t *continuation, const void *cookie,
                             intptr_t slot_offset, intptr_t frame_offset) {
  const neverd_msvc_guard guard = {cookie, slot_offset, frame_offset};
  return neverd_eh_msvc_enter(thunk, context, function, state, floor, frame,
                              continuation, &guard);
}

static uintptr_t readGuardWord(const void *address) {
  uintptr_t result;
  for (unsigned i = 0; i < sizeof(result); ++i)
    ((unsigned char *)&result)[i] =
        ((const volatile unsigned char *)address)[i];
  return result;
}

static void checkGuard(void *Frame) {
  const neverd_msvc_guard *guard =
      (const neverd_msvc_guard *)NEVERD_SLOT(Frame, SlotGuard);
  if (!guard)
    return;
  const char *base = parentOf(Frame);
  const uintptr_t word = readGuardWord(base + guard->slot_offset);
  const uintptr_t decoded = word ^ (uintptr_t)(base + guard->frame_offset);
  /* The x64 CRT also rejects a cookie with nonzero upper 16 bits. */
  if (decoded != readGuardWord(guard->cookie) || (decoded >> 48))
    __fastfail(2); /* FAST_FAIL_STACK_COOKIE_CHECK_FAILURE */
}
#endif

static int sameName(const char *A, const char *B) {
  for (; *A && *A == *B; ++A, ++B) {
  }
  return *A == *B;
}

static void copyBytes(char *To, const char *From, int Count) {
  for (int I = 0; I < Count; ++I)
    To[I] = From[I];
}

/* As __AdjustPointer: the subobject a thrown object is caught as. */
static char *adjust(char *Object, neverd_pmd Displacement) {
  char *Result = Object + Displacement.mdisp;
  if (Displacement.pdisp >= 0)
    Result +=
        *(int *)(*(char **)(Object + Displacement.pdisp) + Displacement.vdisp) +
        Displacement.pdisp;
  return Result;
}

/* vcruntime's end of the program for C++ code, which calls the terminate
   handler in effect. */
__declspec(noreturn) void __cdecl __std_terminate(void);
unsigned long __cdecl _exception_code(void);

/* As __FrameUnwindFilter: a C++ exception that leaves an unwind action ends
   the program; any other passes on. */
static int unwindActionFilter(unsigned long Code) {
  if (Code == 0xE06D7363)
    __std_terminate();
  return 0; /* EXCEPTION_CONTINUE_SEARCH */
}

static void runUnwindAction(const neverd_eh_msvc_unwind *Action, char *Frame) {
  __try {
    if (Action->kind == NEVERD_EH_MSVC_FUNCLET)
      ((void (*)(uintptr_t, uintptr_t))Action->action)(0, (uintptr_t)Frame);
    else if (Action->kind == NEVERD_EH_MSVC_DESTROY)
      ((void (*)(void *))Action->action)(Frame + Action->object);
    else if (Action->kind == NEVERD_EH_MSVC_DESTROY_POINTER)
      ((void (*)(void *))Action->action)(*(void **)(Frame + Action->object));
  } __except (unwindActionFilter(_exception_code())) {
  }
}

/* The function's unwind actions from state From down to state To, as
   __FrameUnwindToState runs them. */
static void unwindStates(const neverd_eh_msvc_function *Function, char *Frame,
                         intptr_t From, intptr_t To) {
  for (intptr_t State = From;
       State != To && State >= 0 && State < Function->states;) {
    const neverd_eh_msvc_unwind *Action = &Function->unwind[State];
    State = Action->to_state;
    runUnwindAction(Action, Frame);
  }
}

static int isCxxException(neverd_exception_record *Record) {
  const uint64_t Magic = Record->ExceptionInformation[0];
  return Record->ExceptionCode == 0xE06D7363 && Record->NumberParameters >= 4 &&
         (Magic == 0x19930520 || Magic == 0x19930521 || Magic == 0x19930522) &&
         Record->ExceptionInformation[2];
}

/* As TypeMatch: the thrown object's catchable type Handler takes, if any. */
static const neverd_catchable_type *takes(const neverd_eh_msvc_handler *Handler,
                                          neverd_exception_record *Record) {
  const neverd_throw_info *Throw =
      (const neverd_throw_info *)Record->ExceptionInformation[2];
  char *Base = (char *)Record->ExceptionInformation[3];
  const neverd_catchable_type_array *Types =
      (const neverd_catchable_type_array *)(Base + Throw->pCatchableTypeArray);
  for (int I = 0; I < Types->nCatchableTypes; ++I) {
    const neverd_catchable_type *Type =
        (const neverd_catchable_type *)(Base + Types->arrayOfCatchableTypes[I]);
    if (!Handler->type)
      return Type;
    const neverd_type_descriptor *Descriptor =
        (const neverd_type_descriptor *)(Base + Type->pType);
    if (!sameName(Handler->type, Descriptor->name))
      continue;
    if ((!(Type->properties & CTByReferenceOnly) ||
         (Handler->adjectives & NEVERD_EH_MSVC_REFERENCE)) &&
        (!(Throw->attributes & TIIsConst) ||
         (Handler->adjectives & NEVERD_EH_MSVC_CONST)) &&
        (!(Throw->attributes & TIIsUnaligned) ||
         (Handler->adjectives & NEVERD_EH_MSVC_UNALIGNED)) &&
        (!(Throw->attributes & TIIsVolatile) ||
         (Handler->adjectives & NEVERD_EH_MSVC_VOLATILE)))
      return Type;
  }
  return 0;
}

/* As __BuildCatchObject: the catch object, from the thrown one. */
static void buildCatchObject(neverd_exception_record *Record,
                             const neverd_eh_msvc_handler *Handler,
                             const neverd_catchable_type *Type, char *Frame) {
  if (!Handler->type || !Handler->object)
    return;
  char *Object = (char *)Record->ExceptionInformation[1];
  char *Base = (char *)Record->ExceptionInformation[3];
  char *Buffer = Frame + Handler->object;
#if defined(NEVERD_EH_MSVC_WINE_BUILTIN_CRT)
  int *InFlight = __processing_throw();
  ++*InFlight;
#endif
  if (Handler->adjectives & NEVERD_EH_MSVC_REFERENCE) {
    *(char **)Buffer = adjust(Object, Type->thisDisplacement);
  } else if (Type->properties & CTIsSimpleType) {
    copyBytes(Buffer, Object, Type->sizeOrOffset);
    if (Type->sizeOrOffset == sizeof(void *) && *(char **)Buffer)
      *(char **)Buffer = adjust(*(char **)Buffer, Type->thisDisplacement);
  } else if (!Type->copyFunction) {
    copyBytes(Buffer, adjust(Object, Type->thisDisplacement),
              Type->sizeOrOffset);
  } else if (Type->properties & CTHasVirtualBase) {
    ((void (*)(void *, void *, int))(Base + Type->copyFunction))(
        Buffer, adjust(Object, Type->thisDisplacement), 1);
  } else {
    ((void (*)(void *, void *))(Base + Type->copyFunction))(
        Buffer, adjust(Object, Type->thisDisplacement));
  }
#if defined(NEVERD_EH_MSVC_WINE_BUILTIN_CRT)
  --*InFlight;
#endif
}

/* The state the function is in: the call's, or while one of its catch
   blocks runs, the catch's. */
static intptr_t stateOf(void *Frame) {
  const intptr_t Active = NEVERD_SLOT(Frame, SlotActiveTry);
  if (!Active)
    return NEVERD_SLOT(Frame, SlotState);
  return functionOf(Frame)->tries[Active - 1].high + 1;
}

int neverd_eh_msvc_frame_handler(neverd_exception_record *Record, void *Frame,
                                 void *Context,
                                 neverd_dispatcher_context *Dispatch) {
#if defined(_M_X64) || defined(__x86_64__)
  checkGuard(Frame);
#endif
  void *NativeFrame = Frame;
#if defined(_M_ARM64) || defined(__aarch64__)
  /* The dispatcher supplies the incoming SP. Private slots start at the
     saved FP of neverd_eh_msvc_enter, one fixed bridge frame below it. */
  Frame = (char *)Frame - 128;
#endif
  const neverd_eh_msvc_function *Function = functionOf(Frame);
  if (Record->ExceptionFlags & (NeverdUnwinding | NeverdExitUnwind)) {
    /* A catch of the function leaves its try first; an exception that goes
       on leaves the function, or the catch block the call is in, whose
       invoke unwinds the rest. */
    const intptr_t To = (Record->ExceptionFlags & NeverdTargetUnwind)
                            ? Function->tries[NEVERD_SLOT(Frame, SlotTry)].low
                            : NEVERD_SLOT(Frame, SlotFloor);
    unwindStates(Function, parentOf(Frame), NEVERD_SLOT(Frame, SlotState), To);
    return NeverdContinueSearch;
  }
  if (!isCxxException(Record))
    return NeverdContinueSearch;
  /* A catch block's invoke asks only the tries inside the catch block, from
     its floor on: a try around the catch block is its parent's, whose
     continuation the catch block cannot reach, and the parent's invoke asks
     it once the exception leaves the catch block. */
  const intptr_t State = stateOf(Frame);
  const intptr_t Floor = NEVERD_SLOT(Frame, SlotFloor);
  for (intptr_t I = 0; I < Function->try_count; ++I) {
    const neverd_eh_msvc_try *Try = &Function->tries[I];
    if (State < Try->low || State > Try->high || Try->low < Floor)
      continue;
    for (intptr_t J = 0; J < Try->count; ++J) {
      const neverd_catchable_type *Type = takes(&Try->handlers[J], Record);
      if (!Type)
        continue;
      NEVERD_SLOT(Frame, SlotTry) = I;
      NEVERD_SLOT(Frame, SlotHandler) = J;
      buildCatchObject(Record, &Try->handlers[J], Type, parentOf(Frame));
      neverd_dispatcher_context Generic = *Dispatch;
      Generic.HandlerData = (void *)&neverd_eh_msvc_funcinfo;
      return __CxxFrameHandler3(Record, NativeFrame, Context, &Generic);
    }
  }
  /* A noexcept function's tables end the program at a C++ exception none of
     its try blocks takes, before the frames below unwind (FindHandler). A
     catch block's invoke leaves that to the function's invoke around it,
     whose try blocks may still take the exception. */
  if (Function->terminates && Floor < 0)
    __std_terminate();
  return NeverdContinueSearch;
}

/* The image this module is: a ThrowInfo's fields are offsets from it. */
extern char __ImageBase;

/* Where neverd_eh_msvc_throw_info builds the runtime's records: inside the
   module, as the offsets require, and never freed, as a ThrowInfo lives as
   long as its image. */
enum { NeverdThrowPoolBytes = 65536 };
static _Alignas(8) char NeverdThrowPool[NeverdThrowPoolBytes];
static long NeverdThrowPoolUsed;
static long NeverdThrowLock;

void abort(void);

static void *takeFromPool(long Bytes) {
  Bytes = (Bytes + 7) & ~7L;
  if (Bytes > NeverdThrowPoolBytes - NeverdThrowPoolUsed)
    abort();
  void *Taken = NeverdThrowPool + NeverdThrowPoolUsed;
  NeverdThrowPoolUsed += Bytes;
  return Taken;
}

static int imageOffset(const void *Address) {
  if (!Address)
    return 0;
  const long long Offset = (const char *)Address - &__ImageBase;
  if (Offset <= 0 || Offset > 0x7fffffffLL)
    abort();
  return (int)Offset;
}

static int nameBytes(const char *Name) {
  int Count = 0;
  while (Name[Count])
    ++Count;
  return Count + 1;
}

void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *Info) {
  void *Built = __atomic_load_n(&Info->built, __ATOMIC_ACQUIRE);
  if (Built)
    return Built;
  while (__atomic_exchange_n(&NeverdThrowLock, 1, __ATOMIC_ACQUIRE))
    ;
  Built = Info->built;
  if (!Built) {
    neverd_throw_info *Throw = takeFromPool(sizeof(neverd_throw_info));
    neverd_catchable_type_array *Types =
        takeFromPool(sizeof(int) * (1 + Info->count));
    Types->nCatchableTypes = (int)Info->count;
    for (intptr_t I = 0; I < Info->count; ++I) {
      const neverd_eh_msvc_catchable *From = &Info->types[I];
      const int Name = nameBytes(From->type);
      neverd_type_descriptor *Descriptor =
          takeFromPool(2 * sizeof(void *) + Name);
      Descriptor->pVFTable = 0;
      Descriptor->spare = 0;
      copyBytes(Descriptor->name, From->type, Name);
      neverd_catchable_type *Type = takeFromPool(sizeof(neverd_catchable_type));
      Type->properties = From->properties;
      Type->pType = imageOffset(Descriptor);
      Type->thisDisplacement.mdisp = From->offset;
      Type->thisDisplacement.pdisp = From->vbtable;
      Type->thisDisplacement.vdisp = From->vbentry;
      Type->sizeOrOffset = From->size;
      Type->copyFunction = imageOffset((const void *)From->copy);
      Types->arrayOfCatchableTypes[I] = imageOffset(Type);
    }
    Throw->attributes = Info->attributes;
    Throw->pmfnUnwind = imageOffset((const void *)Info->destroy);
    Throw->pForwardCompat = 0;
    Throw->pCatchableTypeArray = imageOffset(Types);
    Built = Throw;
    __atomic_store_n(&Info->built, Built, __ATOMIC_RELEASE);
  }
  __atomic_store_n(&NeverdThrowLock, 0, __ATOMIC_RELEASE);
  return Built;
}

#if defined(_M_ARM64) || defined(__aarch64__)
/* An FH3 catch runs in the trampoline's native catch funclet. It cannot
   re-enter the try that selected it. When its own caller has an enclosing
   catch-all, give that scope a separate search frame while preserving the
   original establisher address and the live exception object. */
typedef struct {
  const neverd_eh_msvc_handler *handler;
  uintptr_t parent, result;
} neverd_arm64_catch_call;

static void arm64CatchBody(void *Opaque) {
  neverd_arm64_catch_call *Call = (neverd_arm64_catch_call *)Opaque;
  Call->result = Call->handler->block(0, Call->parent);
}

static int arm64EnclosingCatch(const neverd_eh_msvc_function *Function,
                               const neverd_eh_msvc_try *Inner) {
  for (intptr_t I = 0; I < Function->try_count; ++I) {
    const neverd_eh_msvc_try *Outer = &Function->tries[I];
    if (Outer->low == 0 && Inner->low > Outer->low &&
        Inner->catch_high <= Outer->high && Outer->count == 1 &&
        !Outer->handlers[0].type && !Outer->handlers[0].continuation_count)
      return 1;
  }
  return 0;
}
#endif

/* The catch funclet of the trampoline's FuncInfo: runs the translated catch
   block the handler chose, and resumes past the trampoline's call. */
uint64_t neverd_eh_msvc_catch(uint64_t Unused, uint64_t Frame) {
  (void)Unused;
  const neverd_eh_msvc_try *Try =
      &functionOf((void *)Frame)->tries[NEVERD_SLOT(Frame, SlotTry)];
  const neverd_eh_msvc_handler *Handler =
      &Try->handlers[NEVERD_SLOT(Frame, SlotHandler)];
  const intptr_t Outer = NEVERD_SLOT(Frame, SlotActiveTry);
  const intptr_t PreviousState = NEVERD_SLOT(Frame, SlotState);
  /* Search while the catch runs starts above its try. For unwinding, the
     parent remains at the state the target unwind left live when the
     funclet owns the catch-local states in a separate table. */
  NEVERD_SLOT(Frame, SlotState) =
      Handler->adjectives & NEVERD_EH_MSVC_INDEPENDENT_CATCH_STATES
          ? Try->low
          : Try->high + 1;
  NEVERD_SLOT(Frame, SlotActiveTry) = NEVERD_SLOT(Frame, SlotTry) + 1;
  uintptr_t Continuation;
#if defined(_M_ARM64) || defined(__aarch64__)
  const neverd_eh_msvc_function *Function = functionOf((void *)Frame);
  if (NEVERD_SLOT(Frame, SlotFloor) == -1 && !Handler->continuation_count &&
      !(Handler->adjectives & NEVERD_EH_MSVC_INDEPENDENT_CATCH_STATES) &&
      arm64EnclosingCatch(Function, Try)) {
    neverd_arm64_catch_call Call = {Handler, (uintptr_t)parentOf((void *)Frame),
                                    0};
    /* Only the new frame owns the rest of the unwind during this call. */
    NEVERD_SLOT(Frame, SlotState) = -1;
    NEVERD_SLOT(Frame, SlotActiveTry) = 0;
    if (!neverd_eh_msvc_enter(arm64CatchBody, &Call, Function, Try->high + 1,
                              -1, (void *)Call.parent, &Continuation, 0))
      Continuation = Call.result;
  } else
#endif
    Continuation = Handler->block(0, (uintptr_t)parentOf((void *)Frame));
  /* A handler that lists its continuations takes the one whose index the
     block returned, as __CxxFrameHandler4 does. */
  if (Continuation < (uintptr_t)Handler->continuation_count)
    Continuation = Handler->continuations[Continuation];
  NEVERD_SLOT(Frame, SlotActiveTry) = Outer;
  NEVERD_SLOT(Frame, SlotState) = PreviousState;
  *(uintptr_t *)NEVERD_SLOT(Frame, SlotContinuation) = Continuation;
  return (uint64_t)&neverd_eh_msvc_caught;
}

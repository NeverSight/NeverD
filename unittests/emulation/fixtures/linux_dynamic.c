//===- linux_dynamic.c - A program entered through its interpreter --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A freestanding program linked with a PT_INTERP. After its interpreter
/// runs, the auxiliary vector must still name the program's own entry, and
/// AT_BASE the interpreter's base.
///
//===----------------------------------------------------------------------===//
typedef unsigned long U64;
#define NEVERD_INTERPRETER_VALUE(Name, Value) static const U64 Name = Value;
#define NEVERD_INTERPRETER_TEXT(Name, Text) static const char Name[] = Text;
#include "LinuxInterpreterCases.def"
#undef NEVERD_INTERPRETER_TEXT
#undef NEVERD_INTERPRETER_VALUE
#if defined(__aarch64__)
enum { Write = 64, Exit = 93 };
#else
enum { Write = 1, Exit = 60 };
#endif

// Hidden, so its address is PC-relative: the interpreter relocates nothing.
void _start(void) __attribute__((visibility("hidden")));
U64 linux_service(U64 Number, U64 A, U64 B, U64 C);

static void finish(U64 Status) {
  linux_service(Exit, Status, 0, 0);
  __builtin_trap();
}

void process_main(U64 *Stack) {
  U64 *Cursor = Stack + 1 + Stack[0] + 1;
  while (*Cursor)
    ++Cursor;
  U64 Base = 0, Entry = 0;
  for (++Cursor; *Cursor; Cursor += 2) {
    if (Cursor[0] == AuxBase)
      Base = Cursor[1];
    else if (Cursor[0] == AuxEntry)
      Entry = Cursor[1];
  }
  if (Entry != (U64)&_start)
    finish(ProgramEntryStatus);
  if (Base != InterpreterBase)
    finish(ProgramBaseStatus);
  linux_service(Write, 1, (U64)ProgramLine, sizeof ProgramLine - 1);
  finish(0);
}

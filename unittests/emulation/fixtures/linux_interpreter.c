//===- linux_interpreter.c - A freestanding ELF interpreter ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Entered as a program's PT_INTERP: checks that AT_BASE is its own load
/// address and that AT_PHDR, AT_PHENT and AT_ENTRY describe the program,
/// reports its base, then enters the program on the original stack, as a
/// dynamic linker does once there is nothing to load.
///
//===----------------------------------------------------------------------===//
typedef unsigned long U64;
typedef unsigned int U32;
typedef unsigned short U16;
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
enum { ProgramHeaderKind = 6, LoadKind = 1 };

struct FileHeader {
  unsigned char Ident[16];
  U16 Type, Machine;
  U32 Version;
  U64 Entry, ProgramHeaders, SectionHeaders;
  U32 Flags;
  U16 Size, ProgramHeaderSize, ProgramHeaderCount;
  U16 SectionHeaderSize, SectionHeaderCount, SectionNames;
};
struct ProgramHeader {
  U32 Kind, Flags;
  U64 Offset, Address, PhysicalAddress, FileSize, MemorySize, Alignment;
};

// The linker places this interpreter's own file header at its load address.
// Hidden, so its address is PC-relative: nothing here may need relocating.
extern const struct FileHeader __ehdr_start
    __attribute__((visibility("hidden")));
U64 linux_service(U64 Number, U64 A, U64 B, U64 C);

static void finish(U64 Status) {
  linux_service(Exit, Status, 0, 0);
  __builtin_trap();
}

__attribute__((noreturn)) static void enter(U64 *Stack, U64 Entry) {
#if defined(__aarch64__)
  __asm__ volatile("mov sp, %0\n\tbr %1" : : "r"(Stack), "r"(Entry) : "memory");
#else
  // The x86-64 ABI passes no termination function in RDX.
  __asm__ volatile("mov %0, %%rsp\n\txor %%edx, %%edx\n\tjmp *%1"
                   :
                   : "r"(Stack), "r"(Entry)
                   : "memory", "rdx");
#endif
  __builtin_unreachable();
}

void process_main(U64 *Stack) {
  U64 *Cursor = Stack + 1 + Stack[0] + 1;
  while (*Cursor)
    ++Cursor;
  U64 Base = 0, Headers = 0, HeaderSize = 0, HeaderCount = 0, Entry = 0;
  for (++Cursor; *Cursor; Cursor += 2) {
    if (Cursor[0] == AuxBase)
      Base = Cursor[1];
    else if (Cursor[0] == AuxPhdr)
      Headers = Cursor[1];
    else if (Cursor[0] == AuxPhent)
      HeaderSize = Cursor[1];
    else if (Cursor[0] == AuxPhnum)
      HeaderCount = Cursor[1];
    else if (Cursor[0] == AuxEntry)
      Entry = Cursor[1];
  }
  if (Base != (U64)&__ehdr_start)
    finish(BaseStatus);
  // The program's PT_PHDR gives its bias, and the segment holding file
  // offset zero its file header.
  const struct ProgramHeader *Program = (const struct ProgramHeader *)Headers;
  if (HeaderSize != sizeof(struct ProgramHeader) || !Headers)
    finish(HeadersStatus);
  U64 Bias = 0, File = 0;
  int Found = 0;
  for (U64 I = 0; I < HeaderCount; ++I)
    if (Program[I].Kind == ProgramHeaderKind) {
      Bias = Headers - Program[I].Address;
      Found = 1;
    }
  for (U64 I = 0; I < HeaderCount; ++I)
    if (Program[I].Kind == LoadKind && !Program[I].Offset)
      File = Bias + Program[I].Address;
  if (!Found || !File)
    finish(HeadersStatus);
  const struct FileHeader *Header = (const struct FileHeader *)File;
  if (Header->Entry + Bias != Entry || Header->ProgramHeaders + File != Headers)
    finish(EntryStatus);
  char Line[sizeof InterpreterPrefix + 16];
  U64 Size = 0;
  for (; InterpreterPrefix[Size]; ++Size)
    Line[Size] = InterpreterPrefix[Size];
  for (int Shift = 60; Shift >= 0; Shift -= 4)
    Line[Size++] = "0123456789abcdef"[(Base >> Shift) & 15];
  Line[Size++] = '\n';
  linux_service(Write, 1, (U64)Line, Size);
  enter(Stack, Entry);
}

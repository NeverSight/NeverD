//===- FastLibraryRecordTests.cpp - What library headers declare ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast route takes what the headers NeverD embeds declare of the
/// routines an image imports: which structure a pointer is to, and how many
/// arguments a call passes.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastImageNames.h"
#include "../../lib/fast/FastSummary.h"
#include "FastTestImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <future>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Base = 0x401000;
constexpr va_t Slots = 0x404000;

using Entries = std::vector<std::pair<va_t, std::string>>;

// System V x86-64 functions. The slots of the imports follow each other at
// 0x404000 in the order of LinuxRoutines.
//
//   opens:     push %rbp; mov %rsp, %rbp; sub $32, %rsp; mov %rdi, -24(%rbp);
//              mov -24(%rbp), %rax; lea mode, %rsi; mov %rax, %rdi; call
//              *fopen; mov %rax, -8(%rbp); cmpq $0, -8(%rbp); jne 1f; mov $-1,
//              %eax; leave; ret; 1: mov -8(%rbp), %rax; mov %rax, %rdi; call
//              *fclose; leave; ret
//   closes:    sub $8, %rsp; call *fclose; add $1, %eax; add $8, %rsp; ret
//   hands_closes: sub $8, %rsp; call closes; add $1, %eax; add $8, %rsp; ret
//   mode_of:   push %rbx; mov %rsi, %rbx; call *stat; mov 24(%rbx), %eax; pop
//              %rbx; ret
//   hands_mode: sub $8, %rsp; call mode_of; add $1, %eax; add $8, %rsp; ret
//   last_byte: push %rbx; mov %rsi, %rbx; call *stat; movzbl 143(%rbx), %eax;
//              pop %rbx; ret
//   past_it:   push %rbx; mov %rsi, %rbx; call *stat; mov 141(%rbx), %eax; pop
//              %rbx; ret
//   before_it: push %rbx; mov %rsi, %rbx; call *stat; mov -8(%rbx), %eax; pop
//              %rbx; ret
//   hands_past: sub $8, %rsp; call past_it; add $1, %eax; add $8, %rsp; ret
//   two_of_them: push %rbx; mov %rdi, %rbx; call *fclose; mov %rbx, %rdi; call
//              *closedir; add $1, %eax; pop %rbx; ret
//   hands_two: sub $8, %rsp; call two_of_them; add $1, %eax; add $8, %rsp; ret
//   first_name: push %rbp; mov %rsp, %rbp; sub $32, %rsp; mov %rdi, -24(%rbp);
//              mov -24(%rbp), %rax; mov %rax, %rdi; call *readdir; mov %rax,
//              -8(%rbp); cmpq $0, -8(%rbp); jne 1f; mov $0, %eax; leave; ret;
//              1: mov -8(%rbp), %rax; movzbl 19(%rax), %eax; leave; ret
//   name_length: push %rbp; mov %rsp, %rbp; sub $32, %rsp; mov %rdi,
//              -24(%rbp); mov -24(%rbp), %rax; mov %rax, %rdi; call *readdir;
//              mov %rax, -8(%rbp); cmpq $0, -8(%rbp); jne 1f; mov $0, %eax;
//              leave; ret; 1: mov -8(%rbp), %rax; add $19, %rax; mov %rax,
//              -16(%rbp); cmpl $0, -8(%rbp); je 2f; addq $1, -16(%rbp); 2: mov
//              -16(%rbp), %rax; mov %rax, %rdi; call *strlen; leave; ret
//   keeps_it:  push %rbp; mov %rsp, %rbp; sub $32, %rsp; mov %edi, -20(%rbp);
//              lea dot, %rdi; call *opendir; mov %rax, -8(%rbp); movq $0,
//              -16(%rbp); cmpl $0, -20(%rbp); je 1f; mov -8(%rbp), %rax; mov
//              %rax, -16(%rbp); 1: mov -16(%rbp), %rax; leave; ret
//   hours:     push %rbx; mov %rdi, %rbx; call *mktime; mov 8(%rbx), %eax; pop
//              %rbx; ret
//   is_open:   xor %eax, %eax; test %rdi, %rdi; je 1f; sub $8, %rsp; call
//              *fileno; add $8, %rsp; 1: add $1, %eax; ret
//   no_name:   push %rbx; mov %rdi, %rbx; call *strlen; mov %rbx, %rdi; call
//              *fclose; add $1, %eax; pop %rbx; ret
//   undeclared: push %rbx; mov %rdi, %rbx; call *fileno; mov (%rbx), %eax; pop
//              %rbx; ret
constexpr uint8_t Linux[] = {
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0x7d, 0xe8,
    0x48, 0x8b, 0x45, 0xe8, 0x48, 0x8d, 0x35, 0xe9, 0x0f, 0x00, 0x00, 0x48,
    0x89, 0xc7, 0xff, 0x15, 0xe0, 0x2f, 0x00, 0x00, 0x48, 0x89, 0x45, 0xf8,
    0x48, 0x83, 0x7d, 0xf8, 0x00, 0x75, 0x07, 0xb8, 0xff, 0xff, 0xff, 0xff,
    0xc9, 0xc3, 0x48, 0x8b, 0x45, 0xf8, 0x48, 0x89, 0xc7, 0xff, 0x15, 0xc9,
    0x2f, 0x00, 0x00, 0xc9, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x08,
    0xff, 0x15, 0xae, 0x2f, 0x00, 0x00, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4,
    0x08, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x08, 0xe8, 0xd7, 0xff, 0xff,
    0xff, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x53, 0x48, 0x89, 0xf3, 0xff, 0x15, 0x7e, 0x2f, 0x00, 0x00, 0x8b, 0x43,
    0x18, 0x5b, 0xc3, 0x90, 0x48, 0x83, 0xec, 0x08, 0xe8, 0xe7, 0xff, 0xff,
    0xff, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4, 0x08, 0xc3, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x53, 0x48, 0x89, 0xf3, 0xff, 0x15, 0x4e, 0x2f, 0x00, 0x00, 0x0f, 0xb6,
    0x83, 0x8f, 0x00, 0x00, 0x00, 0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x53, 0x48, 0x89, 0xf3,
    0xff, 0x15, 0x2e, 0x2f, 0x00, 0x00, 0x8b, 0x83, 0x8d, 0x00, 0x00, 0x00,
    0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x53, 0x48, 0x89, 0xf3, 0xff, 0x15, 0x0e, 0x2f,
    0x00, 0x00, 0x8b, 0x43, 0xf8, 0x5b, 0xc3, 0x90, 0x48, 0x83, 0xec, 0x08,
    0xe8, 0xc7, 0xff, 0xff, 0xff, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4, 0x08,
    0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x53, 0x48, 0x89, 0xfb, 0xff, 0x15, 0xce, 0x2e,
    0x00, 0x00, 0x48, 0x89, 0xdf, 0xff, 0x15, 0xed, 0x2e, 0x00, 0x00, 0x83,
    0xc0, 0x01, 0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x48, 0x83, 0xec, 0x08, 0xe8, 0xd7, 0xff, 0xff, 0xff, 0x83, 0xc0, 0x01,
    0x48, 0x83, 0xc4, 0x08, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x55, 0x48, 0x89, 0xe5,
    0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0x7d, 0xe8, 0x48, 0x8b, 0x45, 0xe8,
    0x48, 0x89, 0xc7, 0xff, 0x15, 0x9f, 0x2e, 0x00, 0x00, 0x48, 0x89, 0x45,
    0xf8, 0x48, 0x83, 0x7d, 0xf8, 0x00, 0x75, 0x07, 0xb8, 0x00, 0x00, 0x00,
    0x00, 0xc9, 0xc3, 0x48, 0x8b, 0x45, 0xf8, 0x0f, 0xb6, 0x40, 0x13, 0xc9,
    0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0x7d, 0xe8,
    0x48, 0x8b, 0x45, 0xe8, 0x48, 0x89, 0xc7, 0xff, 0x15, 0x5f, 0x2e, 0x00,
    0x00, 0x48, 0x89, 0x45, 0xf8, 0x48, 0x83, 0x7d, 0xf8, 0x00, 0x75, 0x07,
    0xb8, 0x00, 0x00, 0x00, 0x00, 0xc9, 0xc3, 0x48, 0x8b, 0x45, 0xf8, 0x48,
    0x83, 0xc0, 0x13, 0x48, 0x89, 0x45, 0xf0, 0x83, 0x7d, 0xf8, 0x00, 0x74,
    0x05, 0x48, 0x83, 0x45, 0xf0, 0x01, 0x48, 0x8b, 0x45, 0xf0, 0x48, 0x89,
    0xc7, 0xff, 0x15, 0x39, 0x2e, 0x00, 0x00, 0xc9, 0xc3, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x83, 0xec, 0x20, 0x89, 0x7d, 0xec, 0x48,
    0x8d, 0x3d, 0xe0, 0x0d, 0x00, 0x00, 0xff, 0x15, 0xf8, 0x2d, 0x00, 0x00,
    0x48, 0x89, 0x45, 0xf8, 0x48, 0xc7, 0x45, 0xf0, 0x00, 0x00, 0x00, 0x00,
    0x83, 0x7d, 0xec, 0x00, 0x74, 0x08, 0x48, 0x8b, 0x45, 0xf8, 0x48, 0x89,
    0x45, 0xf0, 0x48, 0x8b, 0x45, 0xf0, 0xc9, 0xc3, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x53, 0x48, 0x89, 0xfb, 0xff, 0x15, 0xf6, 0x2d,
    0x00, 0x00, 0x8b, 0x43, 0x08, 0x5b, 0xc3, 0x90, 0x31, 0xc0, 0x48, 0x85,
    0xff, 0x74, 0x0e, 0x48, 0x83, 0xec, 0x08, 0xff, 0x15, 0x9f, 0x2d, 0x00,
    0x00, 0x48, 0x83, 0xc4, 0x08, 0x83, 0xc0, 0x01, 0xc3, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x53, 0x48, 0x89, 0xfb, 0xff, 0x15, 0xae, 0x2d,
    0x00, 0x00, 0x48, 0x89, 0xdf, 0xff, 0x15, 0x75, 0x2d, 0x00, 0x00, 0x83,
    0xc0, 0x01, 0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x53, 0x48, 0x89, 0xfb, 0xff, 0x15, 0x66, 0x2d, 0x00, 0x00, 0x8b, 0x03,
    0x5b, 0xc3,
};

const Entries LinuxAt = {
    {Base + 0x0, "opens"},         {Base + 0x50, "closes"},
    {Base + 0x70, "hands_closes"}, {Base + 0x90, "mode_of"},
    {Base + 0xa0, "hands_mode"},   {Base + 0xc0, "last_byte"},
    {Base + 0xe0, "past_it"},      {Base + 0x100, "before_it"},
    {Base + 0x110, "hands_past"},  {Base + 0x130, "two_of_them"},
    {Base + 0x150, "hands_two"},   {Base + 0x170, "first_name"},
    {Base + 0x1b0, "name_length"}, {Base + 0x210, "keeps_it"},
    {Base + 0x250, "hours"},       {Base + 0x260, "is_open"},
    {Base + 0x280, "no_name"},     {Base + 0x2a0, "undeclared"},
};

constexpr char LinuxStrings[] = "r\0" // f_mode, 0x402000
                                ".";  // f_dot, 0x402002
constexpr const char *LinuxRoutines[] = {
    "fopen",    "fclose", "fileno", "stat",      "opendir", "readdir",
    "closedir", "strlen", "time",   "localtime", "mktime"};

// Windows x64 functions. The slots of the imports follow each other as
// WindowsRoutines names them.
//
//   title:     sub $40, %rsp; call *SetWindowTextW; add $1, %eax; add $40,
//              %rsp; ret
//   hands_title: sub $40, %rsp; call title; add $1, %eax; add $40, %rsp; ret
//   corner:    push %rbx; sub $32, %rsp; mov %rdx, %rbx; call *ClientToScreen;
//              mov 4(%rbx), %eax; add $32, %rsp; pop %rbx; ret
//   inside:    sub $40, %rsp; call *PtInRect; add $1, %eax; add $40, %rsp; ret
//   limits:    sub $40, %rsp; call *SetMiterLimit; add $1, %eax; add $40,
//              %rsp; ret
//   waits:     push %rbx; sub $32, %rsp; mov %rcx, %rbx; call
//              *EnterCriticalSection; mov %rbx, %rcx; call
//              *LeaveCriticalSection; mov $1, %eax; add $32, %rsp; pop %rbx;
//              ret
//   unknown:   sub $40, %rsp; call *NobodysRoutine; add $1, %eax; add $40,
//              %rsp; ret
constexpr uint8_t Windows[] = {
    0x48, 0x83, 0xec, 0x28, 0xff, 0x15, 0xf6, 0x2f, 0x00, 0x00, 0x83, 0xc0,
    0x01, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x28,
    0xe8, 0xd7, 0xff, 0xff, 0xff, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4, 0x28,
    0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd3,
    0xff, 0x15, 0xba, 0x2f, 0x00, 0x00, 0x8b, 0x43, 0x04, 0x48, 0x83, 0xc4,
    0x20, 0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x48, 0x83, 0xec, 0x28, 0xff, 0x15, 0xa6, 0x2f, 0x00, 0x00, 0x83, 0xc0,
    0x01, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x28,
    0xff, 0x15, 0x8e, 0x2f, 0x00, 0x00, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4,
    0x28, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb,
    0xff, 0x15, 0x72, 0x2f, 0x00, 0x00, 0x48, 0x89, 0xd9, 0xff, 0x15, 0x71,
    0x2f, 0x00, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x20,
    0x5b, 0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90,
    0x90, 0x90, 0x90, 0x90, 0x48, 0x83, 0xec, 0x28, 0xff, 0x15, 0x56, 0x2f,
    0x00, 0x00, 0x83, 0xc0, 0x01, 0x48, 0x83, 0xc4, 0x28, 0xc3,
};

const Entries WindowsAt = {
    {Base + 0x0, "title"},    {Base + 0x20, "hands_title"},
    {Base + 0x40, "corner"},  {Base + 0x60, "inside"},
    {Base + 0x80, "limits"},  {Base + 0xa0, "waits"},
    {Base + 0xd0, "unknown"},
};

constexpr const char *WindowsRoutines[] = {
    "SetWindowTextW", "ClientToScreen",       "PtInRect",
    "SetMiterLimit",  "EnterCriticalSection", "LeaveCriticalSection",
    "NobodysRoutine"};

// AArch64 functions, with the slots of LinuxRoutines.
//
//   closes:    stp x29, x30, [sp, #-16]!; mov x29, sp; adrp x8, got_fclose;
//              ldr x8, [x8, :lo12:got_fclose]; blr x8; add w0, w0, #1; ldp
//              x29, x30, [sp], #16; ret
//   mode_of:   stp x29, x30, [sp, #-32]!; str x19, [sp, #16]; mov x29, sp; mov
//              x19, x1; adrp x8, got_stat; ldr x8, [x8, :lo12:got_stat]; blr
//              x8; ldr w0, [x19, #16]; ldr x19, [sp, #16]; ldp x29, x30, [sp],
//              #32; ret
//   hands_closes: stp x29, x30, [sp, #-16]!; mov x29, sp; bl closes; add w0,
//              w0, #1; ldp x29, x30, [sp], #16; ret
//   hands_mode: stp x29, x30, [sp, #-16]!; mov x29, sp; bl mode_of; add w0,
//              w0, #1; ldp x29, x30, [sp], #16; ret
constexpr uint8_t Aligned[] = {
    0xfd, 0x7b, 0xbf, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0x08, 0x00, 0x00, 0xf0,
    0x08, 0x05, 0x40, 0xf9, 0x00, 0x01, 0x3f, 0xd6, 0x00, 0x04, 0x00, 0x11,
    0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6, 0xfd, 0x7b, 0xbe, 0xa9,
    0xf3, 0x0b, 0x00, 0xf9, 0xfd, 0x03, 0x00, 0x91, 0xf3, 0x03, 0x01, 0xaa,
    0x08, 0x00, 0x00, 0xf0, 0x08, 0x0d, 0x40, 0xf9, 0x00, 0x01, 0x3f, 0xd6,
    0x60, 0x12, 0x40, 0xb9, 0xf3, 0x0b, 0x40, 0xf9, 0xfd, 0x7b, 0xc2, 0xa8,
    0xc0, 0x03, 0x5f, 0xd6, 0x1f, 0x20, 0x03, 0xd5, 0xfd, 0x7b, 0xbf, 0xa9,
    0xfd, 0x03, 0x00, 0x91, 0xea, 0xff, 0xff, 0x97, 0x00, 0x04, 0x00, 0x11,
    0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6, 0xfd, 0x7b, 0xbf, 0xa9,
    0xfd, 0x03, 0x00, 0x91, 0xec, 0xff, 0xff, 0x97, 0x00, 0x04, 0x00, 0x11,
    0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6,
};

const Entries AlignedAt = {
    {Base + 0x0, "closes"},
    {Base + 0x20, "mode_of"},
    {Base + 0x50, "hands_closes"},
    {Base + 0x68, "hands_mode"},
};

BinaryImage image(llvm::ArrayRef<uint8_t> Code, Arch Machine,
                  BinaryFormat Format, llvm::ArrayRef<const char *> Routines) {
  BinaryImage Image;
  Image.Arch = Machine;
  Image.Bits = Bitness::Bits64;
  Image.Format = Format;
  Image.Base = 0x400000;
  Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.begin(), Code.end());
  const auto *Text = reinterpret_cast<const uint8_t *>(LinuxStrings);
  fasttest::mapBytes(Image, ".rodata", 0x402000, SegmentFlags::Readable, Text,
                     Text + sizeof(LinuxStrings));
  const std::vector<uint8_t> Empty(8 * Routines.size(), 0);
  fasttest::mapBytes(Image, ".got", Slots,
                     SegmentFlags::Readable | SegmentFlags::Writable,
                     Empty.data(), Empty.data() + Empty.size());
  for (size_t I = 0; I != Routines.size(); ++I)
    fasttest::bindImport(Image, Routines[I], Slots + 8 * I);
  return Image;
}

BinaryImage linuxImage(llvm::ArrayRef<uint8_t> Code, Arch Machine) {
  BinaryImage Image = image(Code, Machine, BinaryFormat::ELF, LinuxRoutines);
  Image.ELFMetadata.emplace();
  return Image;
}

BinaryImage windowsImage() {
  BinaryImage Image =
      image(Windows, Arch::X64, BinaryFormat::COFF, WindowsRoutines);
  Image.DynInfo.PESubsystem = 2;
  return Image;
}

/// That the text \p Text of the function \p Name has \p Lines.
void expectLines(const std::string &Text, const char *Name,
                 std::initializer_list<const char *> Lines) {
  const std::string Function = functionText(Text, Name);
  for (const char *Line : Lines)
    EXPECT_NE(Function.find(Line), std::string::npos) << Line << "\n"
                                                      << Function;
}

} // namespace

TEST(FastLibraryRecords, AParameterPointsToWhatTheHeadersSayARoutineTakes) {
  const std::string Text =
      fasttest::decompile(linuxImage(Linux, Arch::X64), LinuxAt);
  // Handed on as it is, by its caller too, and wherever else it goes.
  expectLines(Text, "closes", {" closes(FILE *rdi)\n"});
  expectLines(Text, "hands_closes", {" hands_closes(FILE *rdi)\n"});
  expectLines(Text, "is_open", {" is_open(FILE *rdi)\n"});
  expectLines(Text, "hours", {" hours(struct tm *rdi)\n"});
  // What lies in the record is read by its place.
  expectLines(Text, "mode_of",
              {" mode_of(uint8_t *rdi, struct stat *rsi)\n",
               "*(uint32_t *)((uint64_t)rsi + 0x18)"});
  expectLines(Text, "hands_mode", {"(uint8_t *rdi, struct stat *rsi)\n"});
  expectLines(Text, "last_byte", {"(uint8_t *rdi, struct stat *rsi)\n"});
  // The headers do not say what lies in a stream, and need not.
  expectLines(Text, "undeclared", {" undeclared(FILE *rdi)\n"});
}

TEST(FastLibraryRecords, WhatTheCodeDoesOutranksTheHeaders) {
  const std::string Text =
      fasttest::decompile(linuxImage(Linux, Arch::X64), LinuxAt);
  // Four bytes of which the last lies behind the record, and some in front.
  expectLines(Text, "past_it", {" past_it(uint8_t *rdi, void *rsi)\n"});
  expectLines(Text, "before_it", {" before_it(uint8_t *rdi, void *rsi)\n"});
  expectLines(Text, "hands_past", {" hands_past(uint8_t *rdi, void *rsi)\n"});
  // A string is no record, and one thing is not two of them.
  expectLines(Text, "no_name", {" no_name(uint8_t *rdi)\n"});
  expectLines(Text, "two_of_them", {" two_of_them(uint64_t rdi)\n"});
  expectLines(Text, "hands_two", {" hands_two(uint64_t rdi)\n"});
}

TEST(FastLibraryRecords, ASlotHoldsWhatTheHeadersSayARoutineReturns) {
  const std::string Text =
      fasttest::decompile(linuxImage(Linux, Arch::X64), LinuxAt);
  expectLines(Text, "opens", {"    FILE *var_8;\n", "    var_8 = fopen("});
  expectLines(Text, "first_name",
              {"    struct dirent *var_8;\n", "(DIR *var_18 /* rdi */)\n"});
  // One given nothing or what another one holds holds the same.
  expectLines(Text, "keeps_it", {"    DIR *var_10;\n", "    DIR *var_8;\n"});
  // One whose first four bytes are read as a number is one.
  expectLines(Text, "name_length",
              {"    uint64_t var_8;\n", "(DIR *var_18 /* rdi */)\n"});
}

TEST(FastLibraryRecords, EveryMachineTheHeadersAreForHasThem) {
  const std::string Text =
      fasttest::decompile(linuxImage(Aligned, Arch::AArch64), AlignedAt);
  for (const char *Name : {"closes", "hands_closes"})
    expectLines(Text, Name, {"(FILE *x0)\n"});
  for (const char *Name : {"mode_of", "hands_mode"})
    expectLines(Text, Name, {"(uint8_t *x0, struct stat *x1)\n"});
}

// Which routines a program without a known library calls says nothing of what
// they take.
TEST(FastLibraryRecords, AnImageOfNoLibraryNamesNone) {
  const std::string Text = fasttest::decompile(
      image(Linux, Arch::X64, BinaryFormat::ELF, LinuxRoutines), LinuxAt);
  EXPECT_EQ(Text.find("struct "), std::string::npos) << Text;
  EXPECT_EQ(Text.find("FILE "), std::string::npos) << Text;
}

TEST(FastLibraryRecords, ACallPassesTheArgumentsTheHeadersList) {
  const std::string Text = fasttest::decompile(windowsImage(), WindowsAt);
  // The second one stays in the register the function took it in.
  expectLines(Text, "title",
              {" title(HWND rcx, uint64_t rdx)\n", "SetWindowTextW(rcx, rdx)"});
  expectLines(Text, "hands_title",
              {" hands_title(HWND rcx, uint64_t rdx)\n", "title(rcx, rdx)"});
  expectLines(Text, "corner",
              {" corner(HWND rcx, POINT *rdx)\n", "ClientToScreen(rcx, rdx)"});
  // A record passed by its value takes one, and so does a floating number.
  expectLines(Text, "inside",
              {" inside(RECT *rcx, uint64_t rdx)\n", "PtInRect(rcx, rdx)"});
  expectLines(Text, "limits", {"SetMiterLimit(rcx, xmm1_0, r8)"});
  expectLines(Text, "waits", {" waits(RTL_CRITICAL_SECTION *rcx)\n"});
}

TEST(FastLibraryRecords, IndependentReadsBorrowOnlyBoundSpellings) {
  fast::ListedNames Listed;
  fast::ImageImports Bound;
  Bound.Imports[Slots] = "first_word";
  Bound.Imports[Slots + 8] = "other_word";
  const auto *Original = &Bound.Imports.find(Slots)->second;
  const auto *Other = &Bound.Imports.find(Slots + 8)->second;
  fast::ImageNames One(Listed, Bound), Two(Listed, Bound);
  llvm::DenseSet<va_t> Observed;
  One.ImportReads = &Observed;
  EXPECT_EQ(One.findImport(Slots), Original);
  EXPECT_EQ(Two.findImport(Slots), Original);
  One.nameThunk(Base, Slots);
  One.nameThunk(Base + 8, Base);
  One.nameThunk(Base, Slots + 8);
  One.nameThunk(Slots, Slots + 8);
  EXPECT_TRUE(Observed.empty());
  EXPECT_EQ(One.importAt(Base), Original);
  EXPECT_EQ(One.importAt(Base + 8), Original);
  EXPECT_EQ(One.importAt(Slots), Original);
  EXPECT_EQ(Observed.size(), 3u);
  EXPECT_TRUE(Observed.contains(Base));
  EXPECT_TRUE(Observed.contains(Base + 8));
  EXPECT_TRUE(Observed.contains(Slots));
  EXPECT_EQ(Two.importAt(Base), nullptr);
  EXPECT_EQ(Two.importAt(Base + 8), nullptr);
  Two.nameThunk(Base, Slots + 8);
  EXPECT_EQ(Two.importAt(Base), Other);
  EXPECT_EQ(One.importAt(Base), Original);
  EXPECT_EQ(Bound.Imports.size(), 2u);
}

TEST(FastLibraryRecords, OnlyTheRefiningReaderEditsAnImportSlot) {
  llvm::DenseMap<va_t, fast::CalleeFacts> Catalog;
  auto &Original = Catalog[Slots];
  Original.Declared = true;
  Original.Arguments.Integers = 2;
  Original.Parameters[0].Uses = fast::ParameterFact::IsString;

  fast::CallFacts First, Second;
  First.DeclaredSlots = Second.DeclaredSlots = &Catalog;
  fast::FunctionDependencies Seen;
  First.Dependencies = &Seen;
  EXPECT_EQ(First.find(Slots, true), &Original);
  EXPECT_EQ(First.find(Slots, false), nullptr);
  EXPECT_EQ(First.find(Slots + 8, true), nullptr);
  EXPECT_TRUE(Seen.Functions.contains(Slots));
  EXPECT_TRUE(Seen.Slots.contains(Slots));
  EXPECT_TRUE(Seen.Slots.contains(Slots + 8));

  auto &Local = First.editSlot(Slots);
  EXPECT_NE(&Local, &Original);
  EXPECT_TRUE(Local.Declared);
  EXPECT_EQ(Local.Arguments.Integers, 2u);
  EXPECT_EQ(static_cast<unsigned>(Local.Parameters[0].Uses),
            fast::ParameterFact::IsString);
  Local.Arguments.Integers = 1;
  First.editSlot(Slots).Variadic = true;
  First.editSlot(Slots + 8).Declared = true;
  ASSERT_NE(First.find(Slots, true), nullptr);
  EXPECT_EQ(First.find(Slots, true)->Arguments.Integers, 1u);
  EXPECT_TRUE(First.find(Slots, true)->Variadic);
  EXPECT_EQ(First.find(Slots, false), nullptr);
  EXPECT_EQ(Second.find(Slots, true), &Original);
  EXPECT_EQ(Original.Arguments.Integers, 2u);
  EXPECT_FALSE(Original.Variadic);
  EXPECT_EQ(Second.find(Slots + 8, true), nullptr);
  EXPECT_EQ(Catalog.size(), 1u);
}

TEST(FastLibraryRecords, ConcurrentFirstReadsUseTheirOwnImportResults) {
  const BinaryImage Image = linuxImage(Linux, Arch::X64);
  const fast::FastViewReader Reader(Image, LinuxAt);
  // Two callers of different slots start from the same image declarations.
  constexpr va_t Opens = Base, FirstName = Base + 0x170;
  fast::FastDecompileOutput File, Directory;
  auto First = std::async(std::launch::async,
                          [&] { return Reader.readLocal(Opens, File); });
  auto Second = std::async(std::launch::async, [&] {
    return Reader.readLocal(FirstName, Directory);
  });
  auto Error = llvm::joinErrors(First.get(), Second.get());
  ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
  const auto Check = [&](va_t Entry, const fast::FastDecompileOutput &Read) {
    fast::FastDecompileOutput Single;
    auto Failure = fast::fastDecompileFunction(Image, LinuxAt, Entry, Single);
    ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
    ASSERT_EQ(Single.Functions.size(), 1u);
    ASSERT_EQ(Read.Functions.size(), 1u);
    const auto &Body = Read.Functions.front();
    EXPECT_TRUE(Body.LeftOut.empty());
    EXPECT_EQ(Body.Text, Single.Functions.front().Text);
    EXPECT_EQ(Body.Instructions, Single.Functions.front().Instructions);
    EXPECT_EQ(Body.Lines, Single.Functions.front().Lines);
  };
  Check(FirstName, Directory);
  Check(Opens, File);
}

TEST(FastLibraryRecords, OnlyDeclaredPairsPersistAcrossLocalReads) {
  // Call a slot, then use the high or the low result. The same imported
  // name occurs in both callers, only one of which consumes EDX.
  // The first import is unknown. The compiler routine always returns
  // two words. A third slot keeps the observations sparse.
  constexpr uint8_t Code[] = {
      0xff, 0x15, 0x00, 0x40, 0x40, 0x00, 0x89, 0xd0, 0xc3, 0xff, 0x15,
      0x00, 0x40, 0x40, 0x00, 0xc3, 0xff, 0x15, 0x08, 0x40, 0x40, 0x00,
      0x89, 0xd0, 0xc3, 0xff, 0x15, 0x08, 0x40, 0x40, 0x00, 0xc3,
  };
  const Entries Functions = {{Base, "upper_word"},
                             {Base + 9, "lowest_word"},
                             {Base + 16, "upper_product"},
                             {Base + 25, "low_product"}};
  BinaryImage Image = image(Code, Arch::X86, BinaryFormat::ELF,
                            {"split_words", "__muldi3", "unused_word"});
  Image.Bits = Bitness::Bits32;
  Image.ELFMetadata.emplace();
  const fast::FastViewReader Reader(Image, Functions);
  for (unsigned Index : {1u, 0u, 2u, 3u, 1u, 2u, 0u}) {
    const auto &[Address, Name] = Functions[Index];
    SCOPED_TRACE(Name);
    fast::FastDecompileOutput Single, Local;
    auto Error = fast::fastDecompileFunction(Image, Functions, Address, Single);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    Error = Reader.readLocal(Address, Local);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    ASSERT_EQ(Local.Functions.size(), 1u);
    ASSERT_EQ(Single.Functions.size(), 1u);
    const auto &Text = Local.Functions.front().Text;
    EXPECT_EQ(Text, Single.Functions.front().Text);
    EXPECT_EQ(Text.find(">> 32") != std::string::npos, Index == 0 || Index == 2)
        << Text;
    EXPECT_EQ(Text.find("uint64_t") != std::string::npos, Index != 1) << Text;
  }
}

TEST(FastLibraryRecords, LocalReadsKeepOnlyTheImagesImportDeclarations) {
  const auto Check = [](const BinaryImage &Image, const Entries &Functions) {
    const fast::FastViewReader Reader(Image, Functions);
    for (const auto &[Address, Name] : Functions) {
      SCOPED_TRACE(Name);
      fast::FastDecompileOutput Single;
      auto Error =
          fast::fastDecompileFunction(Image, Functions, Address, Single);
      ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
      ASSERT_EQ(Single.Functions.size(), 1u);
      // A page can discover extra thunks while following callees. A local
      // read starts with the same imports as a fresh one-off read.
      auto Page = Reader.read(Address);
      ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
      fast::FastDecompileOutput Local;
      Error = Reader.readLocal(Address, Local);
      ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
      ASSERT_EQ(Local.Functions.size(), 1u);
      const auto &Got = Local.Functions.front();
      const auto &Want = Single.Functions.front();
      EXPECT_EQ(Got.Text, Want.Text);
      EXPECT_EQ(Got.Instructions, Want.Instructions);
      EXPECT_EQ(Got.Lines, Want.Lines);
      EXPECT_EQ(Got.LeftOut, Want.LeftOut);
    }
  };
  Check(linuxImage(Linux, Arch::X64), LinuxAt);
  Check(windowsImage(), WindowsAt);
  Check(linuxImage(Aligned, Arch::AArch64), AlignedAt);
}

// What a function tells its callers depends neither on the order they are read
// in nor on which are written.
TEST(FastLibraryRecords, EveryOrderAndEveryPageReadsTheSame) {
  const auto Same = [](const BinaryImage &Image, const Entries &Functions) {
    const std::string Whole = fasttest::decompile(Image, Functions);
    const std::string Again = fasttest::decompile(
        Image, Entries(Functions.rbegin(), Functions.rend()));
    const fast::FastViewReader Reader(Image, Functions);
    unsigned Pages = 0;
    for (const auto &[Address, Name] : Functions) {
      const std::string Text = functionText(Whole, Name);
      EXPECT_EQ(functionText(Again, Name), Text) << Name;
      auto Page = Reader.read(Address);
      if (!Page) {
        ADD_FAILURE() << Name << ": " << llvm::toString(Page.takeError());
        continue;
      }
      if (!*Page)
        continue;
      ++Pages;
      EXPECT_EQ(functionText((*Page)->Text, Name), Text) << Name;
    }
    return Pages;
  };
  Same(linuxImage(Linux, Arch::X64), LinuxAt);
  Same(windowsImage(), WindowsAt);
  // On AArch64 a page is read with the functions its own calls.
  EXPECT_EQ(Same(linuxImage(Aligned, Arch::AArch64), AlignedAt),
            AlignedAt.size());
}

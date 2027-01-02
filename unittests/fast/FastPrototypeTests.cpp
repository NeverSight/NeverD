//===- FastPrototypeTests.cpp - Functions something states ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on functions whose prototypes are stated
/// (neverd/fast/FastPrototype.h), as debug information states them: a
/// hand-assembled Win64 image whose functions read less, more or other than
/// their code alone shows.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/fast/FastPrototype.h"
#include "neverd/fast/FastViewPages.h"
#include "neverd/ir/AArch64/LinuxRoutineSignature.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cstdint>
#include <future>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fast::StatedArgument;
using fast::StatedFunction;
using fast::StatedFunctions;
using fasttest::functionText;
using Result = StatedFunction::Result;

namespace {

constexpr va_t Base = 0x140000000;
constexpr va_t StoresAddress = Base + 0x1000;
constexpr va_t SaysWhether = Base + 0x1010;
constexpr va_t ReadsThird = Base + 0x1020;
constexpr va_t MixesKinds = Base + 0x1030;
constexpr va_t TakesSix = Base + 0x1040;
constexpr va_t ReadsMore = Base + 0x1050;
constexpr va_t TakesMore = Base + 0x1060;
constexpr va_t Halves = Base + 0x1080;
constexpr va_t CallsStore = Base + 0x1090;
constexpr va_t ReadsStore = Base + 0x10a0;
constexpr va_t CallsSix = Base + 0x10c0;
constexpr va_t CallsMixed = Base + 0x1100;
constexpr va_t CallsMore = Base + 0x1130;

// Each function on a boundary of 16 bytes:
//
//   stores_address: mov %rcx, (%rdx); lea 8(%rcx), %rax; ret
//   says_whether:   xor %eax, %eax; cmp %edx, %ecx; sete %al; ret
//   reads_third:    mov %r8, %rax; ret
//   mixes_kinds:    cvtsi2sd %ecx, %xmm0; mulsd %xmm1, %xmm0;
//                   cvttsd2si %xmm0, %eax; add %r8d, %eax; ret
//   takes_six:      mov 0x30(%rsp), %eax; add %ecx, %eax; ret
//   reads_more:     lea (%rcx,%rdx), %rax; ret
//   takes_more:     mov %rcx, 8(%rsp); mov %rdx, 0x10(%rsp);
//                   mov %r8, 0x18(%rsp); mov %r9, 0x20(%rsp);
//                   lea 0x10(%rsp), %rax; mov %rax, (%rcx); ret
//   halves:         mulss half(%rip), %xmm0; ret
//   calls_store:    sub $0x28, %rsp; call stores_address; add $0x28, %rsp; ret
//   reads_store:    push %rbx; sub $0x20, %rsp; mov %rdx, %rbx;
//                   call stores_address; mov %rax, (%rbx); add $0x20, %rsp;
//                   pop %rbx; ret
//   calls_six:      sub $0x38, %rsp; movl $6, 0x28(%rsp);
//                   movl $5, 0x20(%rsp); mov $4, %r9d; mov $3, %r8d;
//                   mov $2, %edx; mov $1, %ecx; call takes_six;
//                   add $0x38, %rsp; ret
//   calls_mixed:    sub $0x28, %rsp; movsd number(%rip), %xmm1;
//                   mov $7, %r8d; mov $9, %ecx; call mixes_kinds;
//                   add $0x28, %rsp; ret
//   calls_more:     sub $0x28, %rsp; mov $2, %edx; mov $1, %ecx;
//                   call reads_more; add $0x28, %rsp; ret
constexpr uint8_t Code[] = {
    0x48, 0x89, 0x0a, 0x48, 0x8d, 0x41, 0x08, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x31, 0xc0, 0x39, 0xd1, 0x0f, 0x94, 0xc0, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x4c, 0x89, 0xc0, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xf2, 0x0f, 0x2a, 0xc1, 0xf2, 0x0f, 0x59, 0xc1, 0xf2, 0x0f, 0x2c, 0xc0,
    0x44, 0x01, 0xc0, 0xc3, 0x8b, 0x44, 0x24, 0x30, 0x01, 0xc8, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8d, 0x04, 0x11,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x89, 0x4c, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x4c, 0x89,
    0x44, 0x24, 0x18, 0x4c, 0x89, 0x4c, 0x24, 0x20, 0x48, 0x8d, 0x44, 0x24,
    0x10, 0x48, 0x89, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x59, 0x05,
    0x78, 0x0f, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x28, 0xe8, 0x67, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4,
    0x28, 0xc3, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd3,
    0xe8, 0x53, 0xff, 0xff, 0xff, 0x48, 0x89, 0x03, 0x48, 0x83, 0xc4, 0x20,
    0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x38, 0xc7, 0x44, 0x24, 0x28, 0x06, 0x00, 0x00, 0x00,
    0xc7, 0x44, 0x24, 0x20, 0x05, 0x00, 0x00, 0x00, 0x41, 0xb9, 0x04, 0x00,
    0x00, 0x00, 0x41, 0xb8, 0x03, 0x00, 0x00, 0x00, 0xba, 0x02, 0x00, 0x00,
    0x00, 0xb9, 0x01, 0x00, 0x00, 0x00, 0xe8, 0x51, 0xff, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x38, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x28, 0xf2, 0x0f, 0x10, 0x0d,
    0xfc, 0x0e, 0x00, 0x00, 0x41, 0xb8, 0x07, 0x00, 0x00, 0x00, 0xb9, 0x09,
    0x00, 0x00, 0x00, 0xe8, 0x14, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x28,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x28, 0xba, 0x02, 0x00, 0x00,
    0x00, 0xb9, 0x01, 0x00, 0x00, 0x00, 0xe8, 0x0d, 0xff, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x28, 0xc3,
};

// half: 0.5f; number: 2.5
constexpr uint8_t Numbers[] = {
    0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x40,
};

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = CallsStore;
  fasttest::mapBytes(Image, ".text", Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".rdata", Base + 0x2000, SegmentFlags::Readable,
                     std::begin(Numbers), std::end(Numbers));
  return Image;
}

std::vector<std::pair<va_t, std::string>> fixtureFunctions() {
  return {{StoresAddress, "stores_address"}, {SaysWhether, "says_whether"},
          {ReadsThird, "reads_third"},       {MixesKinds, "mixes_kinds"},
          {TakesSix, "takes_six"},           {ReadsMore, "reads_more"},
          {TakesMore, "takes_more"},         {Halves, "halves"},
          {CallsStore, "calls_store"},       {ReadsStore, "reads_store"},
          {CallsSix, "calls_six"},           {CallsMixed, "calls_mixed"},
          {CallsMore, "calls_more"}};
}

constexpr va_t LeavesAddress = Base + 0x3000;
constexpr va_t ComparesAfter = Base + 0x3010;
constexpr va_t AsksObject = Base + 0x3030;
constexpr va_t AsksMember = Base + 0x3040;
constexpr va_t HandsOn = Base + 0x3060;
constexpr va_t MayScale = Base + 0x3070;
constexpr va_t JumpsToScale = Base + 0x3090;
constexpr va_t FailsAfter = Base + 0x30a0;
constexpr va_t StepsBack = Base + 0x30c0;
constexpr va_t SetsLow = Base + 0x30e0;
constexpr va_t WorksWide = Base + 0x3100;
constexpr va_t ReadsBeside = Base + 0x3150;
constexpr va_t TurnsOver = Base + 0x3170;
constexpr va_t KeepsBeside = Base + 0x3190;
constexpr va_t CountsUp = Base + 0x31b0;
constexpr va_t ClearsAfter = Base + 0x31c0;
constexpr va_t CallsEither = Base + 0x31f0;
constexpr va_t EitherWay = Base + 0x3200;
constexpr va_t AsksKept = Base + 0x3220;

// Functions whose calls and ways out leave something open, each on a
// boundary of 16 bytes:
//
//   leaves_address: test %rdx, %rdx; je done; mov %rcx, (%rdx);
//                   lea 8(%rcx), %rax; done: ret
//   compares_after: push %rbx; sub $0x20, %rsp; mov %r8d, %ebx;
//                   call leaves_address; cmp $1, %ebx; sete %al;
//                   add $0x20, %rsp; pop %rbx; ret
//   asks_object:    mov (%rcx), %rax; xorps %xmm1, %xmm1; jmp *0x38(%rax)
//   asks_member:    mov %rcx, %r9; lea 0x48(%rcx), %rdx;
//                   mov 0x30(%rcx), %rcx; add $0x14, %r9;
//                   movaps %xmm1, %xmm2; mov (%rcx), %rax; jmp *0x78(%rax)
//   hands_on:       mov (%rcx), %rax; xor %r8d, %r8d; jmp *0x58(%rax)
//   may_scale:      test %rdx, %rdx; je done; movss (%rdx), %xmm0;
//                   mulss (%rcx), %xmm0; movss %xmm0, (%rcx); done: ret
//   jumps_to_scale: jmp may_scale
//   fails_after:    push %rbx; sub $0x20, %rsp; mov $-1, %ebx;
//                   call leaves_address; or %ebx, %eax; add $0x20, %rsp;
//                   pop %rbx; ret
//   steps_back:     test %rcx, %rcx; je done; mov (%rcx), %rax;
//                   mov 8(%rcx), %rdx; mov %rax, 8(%rcx);
//                   mov %rdx, (%rcx); done: ret
//   sets_low:       push %rbx; sub $0x20, %rsp; mov %rcx, %rbx;
//                   call steps_back; cmpq $0, (%rbx); sete %dl;
//                   movzbl %dl, %eax; add $0x20, %rsp; pop %rbx; ret
//   works_wide:     vmovups 0x20*N(%rcx), %ymm(8+N) for N from 0 to 7;
//                   test %rdx, %rdx; je done; vmovups (%rdx), %ymm2;
//                   vaddps %ymm2, %ymm8, %ymm8;
//                   done: vmovups %ymm8, (%rcx); ret
//   reads_beside:   push %rbx; sub $0x20, %rsp; mov %rcx, %rbx;
//                   call turns_over; mov %rdx, 0x10(%rbx);
//                   add $0x20, %rsp; pop %rbx; ret
//   turns_over:     steps_back with the two registers exchanged
//   keeps_beside:   push %rbx; sub $0x20, %rsp; mov %rcx, %rbx;
//                   mov 8(%rcx), %rdx; call counts_up;
//                   mov %rdx, 0x10(%rbx); add $0x20, %rsp; pop %rbx; ret
//   counts_up:      test %rcx, %rcx; je done; mov (%rcx), %eax;
//                   inc %eax; mov %eax, (%rcx); done: ret
//   clears_after:   push %rbx; sub $0x20, %rsp; mov %rdx, %rbx;
//                   call leaves_address; cmpq $0, (%rbx); je done;
//                   movq $0, 8(%rbx); done: add $0x20, %rsp; pop %rbx; ret
//   calls_either:   sub $0x28, %rsp; call either_way; add $0x28, %rsp; ret
//   either_way:     test %rdx, %rdx; je other; jmp turns_over;
//                   other: mov $-1, %eax; lock xadd %eax, (%rcx); ret
//   asks_kept:      mov 8(%rcx), %rcx; test %rcx, %rcx; je done;
//                   mov (%rcx), %rax; jmp *0x18(%rax); done: ret
constexpr uint8_t OpenCode[] = {
    0x48, 0x85, 0xd2, 0x74, 0x07, 0x48, 0x89, 0x0a, 0x48, 0x8d, 0x41, 0x08,
    0xc3, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec, 0x20, 0x44, 0x89, 0xc3,
    0xe8, 0xe3, 0xff, 0xff, 0xff, 0x83, 0xfb, 0x01, 0x0f, 0x94, 0xc0, 0x48,
    0x83, 0xc4, 0x20, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x8b, 0x01, 0x0f, 0x57, 0xc9, 0xff, 0x60, 0x38, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x49, 0x89, 0xc9, 0x48, 0x8d, 0x51, 0x48, 0x48,
    0x8b, 0x49, 0x30, 0x49, 0x83, 0xc1, 0x14, 0x0f, 0x28, 0xd1, 0x48, 0x8b,
    0x01, 0xff, 0x60, 0x78, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x8b, 0x01, 0x45, 0x31, 0xc0, 0xff, 0x60, 0x58, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x85, 0xd2, 0x74, 0x0c, 0xf3, 0x0f, 0x10,
    0x02, 0xf3, 0x0f, 0x59, 0x01, 0xf3, 0x0f, 0x11, 0x01, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xeb, 0xde, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec, 0x20, 0xbb, 0xff, 0xff,
    0xff, 0xff, 0xe8, 0x51, 0xff, 0xff, 0xff, 0x09, 0xd8, 0x48, 0x83, 0xc4,
    0x20, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x85, 0xc9, 0x74, 0x0e, 0x48, 0x8b, 0x01, 0x48, 0x8b, 0x51, 0x08,
    0x48, 0x89, 0x41, 0x08, 0x48, 0x89, 0x11, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec,
    0x20, 0x48, 0x89, 0xcb, 0xe8, 0xd3, 0xff, 0xff, 0xff, 0x48, 0x83, 0x3b,
    0x00, 0x0f, 0x94, 0xc2, 0x0f, 0xb6, 0xc2, 0x48, 0x83, 0xc4, 0x20, 0x5b,
    0xc3, 0xcc, 0xcc, 0xcc, 0xc5, 0x7c, 0x10, 0x01, 0xc5, 0x7c, 0x10, 0x49,
    0x20, 0xc5, 0x7c, 0x10, 0x51, 0x40, 0xc5, 0x7c, 0x10, 0x59, 0x60, 0xc5,
    0x7c, 0x10, 0xa1, 0x80, 0x00, 0x00, 0x00, 0xc5, 0x7c, 0x10, 0xa9, 0xa0,
    0x00, 0x00, 0x00, 0xc5, 0x7c, 0x10, 0xb1, 0xc0, 0x00, 0x00, 0x00, 0xc5,
    0x7c, 0x10, 0xb9, 0xe0, 0x00, 0x00, 0x00, 0x48, 0x85, 0xd2, 0x74, 0x08,
    0xc5, 0xfc, 0x10, 0x12, 0xc5, 0x3c, 0x58, 0xc2, 0xc5, 0x7c, 0x11, 0x01,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb, 0xe8, 0x13, 0x00, 0x00,
    0x00, 0x48, 0x89, 0x53, 0x10, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x85, 0xc9, 0x74,
    0x0e, 0x48, 0x8b, 0x11, 0x48, 0x8b, 0x41, 0x08, 0x48, 0x89, 0x51, 0x08,
    0x48, 0x89, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xcb,
    0x48, 0x8b, 0x51, 0x08, 0xe8, 0x0f, 0x00, 0x00, 0x00, 0x48, 0x89, 0x53,
    0x10, 0x48, 0x83, 0xc4, 0x20, 0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x85, 0xc9, 0x74, 0x06, 0x8b, 0x01, 0xff, 0xc0, 0x89, 0x01, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd3,
    0xe8, 0x33, 0xfe, 0xff, 0xff, 0x48, 0x83, 0x3b, 0x00, 0x74, 0x08, 0x48,
    0xc7, 0x43, 0x08, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83, 0xc4, 0x20, 0x5b,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x28, 0xe8, 0x07, 0x00, 0x00,
    0x00, 0x48, 0x83, 0xc4, 0x28, 0xc3, 0xcc, 0xcc, 0x48, 0x85, 0xd2, 0x74,
    0x05, 0xe9, 0x66, 0xff, 0xff, 0xff, 0xb8, 0xff, 0xff, 0xff, 0xff, 0xf0,
    0x0f, 0xc1, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8b, 0x49, 0x08, 0x48, 0x85, 0xc9, 0x74,
    0x06, 0x48, 0x8b, 0x01, 0xff, 0x60, 0x18, 0xc3,
};

BinaryImage openImage() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = ComparesAfter;
  fasttest::mapBytes(Image, ".text", LeavesAddress,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(OpenCode), std::end(OpenCode));
  return Image;
}

std::vector<std::pair<va_t, std::string>> openFunctions() {
  return {{LeavesAddress, "leaves_address"},
          {ComparesAfter, "compares_after"},
          {AsksObject, "asks_object"},
          {AsksMember, "asks_member"},
          {HandsOn, "hands_on"},
          {MayScale, "may_scale"},
          {JumpsToScale, "jumps_to_scale"},
          {FailsAfter, "fails_after"},
          {StepsBack, "steps_back"},
          {SetsLow, "sets_low"},
          {WorksWide, "works_wide"},
          {ReadsBeside, "reads_beside"},
          {TurnsOver, "turns_over"},
          {KeepsBeside, "keeps_beside"},
          {CountsUp, "counts_up"},
          {ClearsAfter, "clears_after"},
          {CallsEither, "calls_either"},
          {EitherWay, "either_way"},
          {AsksKept, "asks_kept"}};
}

// AArch64 functions whose result and first argument share a register, and
// code no list names:
//
//   leaves_first: cbz x1, done; add x0, x0, #8; str x0, [x1]; done: ret
//   passes_first: stp x29, x30, [sp, #-16]!; mov x29, sp; bl leaves_first;
//                 bl to the code after; ldp x29, x30, [sp], #16; ret
//   after it:     str xzr, [x0]; ret
constexpr uint32_t SharedRegisterCode[] = {
    0xb4000061, 0x91002000, 0xf9000020, 0xd65f03c0, 0xa9bf7bfd,
    0x910003fd, 0x97fffffa, 0x94000005, 0xa8c17bfd, 0xd65f03c0,
    0xd503201f, 0xd503201f, 0xf900001f, 0xd65f03c0,
};
constexpr va_t LeavesFirst = Base + 0x1000;
constexpr va_t PassesFirst = Base + 0x1010;

BinaryImage sharedRegisterImage() {
  std::vector<uint8_t> Bytes;
  for (const uint32_t Word : SharedRegisterCode)
    for (unsigned Shift = 0; Shift != 32; Shift += 8)
      Bytes.push_back(static_cast<uint8_t>(Word >> Shift));
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = Base;
  Image.Entry = PassesFirst;
  fasttest::mapBytes(Image, ".text", LeavesFirst,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Bytes.data(), Bytes.data() + Bytes.size());
  return Image;
}

/// Arguments in the convention's places, each given as its bytes, negative
/// for a floating one.
StatedFunction prototype(Result Returns, unsigned Bytes,
                         std::initializer_list<int> Arguments,
                         bool Variadic = false) {
  const TargetRegInfo &Target = getTargetRegInfo(Arch::X64);
  const auto Layout = Target.integerArgumentLayout(BinaryFormat::COFF);
  const auto Floating = Target.floatingParamRegs(BinaryFormat::COFF);
  StatedFunction Function;
  Function.Returns = Returns;
  Function.ResultBytes = static_cast<uint8_t>(Bytes);
  Function.Variadic = Variadic;
  unsigned Position = 0;
  for (int Argument : Arguments) {
    StatedArgument Told;
    Told.Bytes = static_cast<uint8_t>(Argument < 0 ? -Argument : Argument);
    if (Position >= Layout.Registers.size()) {
      Told.In = StatedArgument::Place::Stack;
      Told.At = static_cast<uint32_t>(Layout.EntryStackBase +
                                      8 * (Position - Layout.Registers.size()));
    } else if (Argument < 0) {
      Told.In = StatedArgument::Place::FloatingRegister;
      Told.At = static_cast<uint32_t>(Floating[Position]);
    } else {
      Told.At = static_cast<uint32_t>(Layout.Registers[Position]);
    }
    ++Position;
    Function.Arguments.push_back(Told);
  }
  return Function;
}

std::string
decompile(const BinaryImage &Image,
          const std::vector<std::pair<va_t, std::string>> &Functions,
          const StatedFunctions *Stated,
          fast::FastDecompileStats *Stats = nullptr) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure =
      fast::fastDecompile(Image, Functions, OS, Stats, nullptr, Stated);
  EXPECT_FALSE(static_cast<bool>(Failure));
  llvm::consumeError(std::move(Failure));
  return Text;
}

std::string decompile(const StatedFunctions *Stated,
                      fast::FastDecompileStats *Stats = nullptr) {
  return decompile(fixtureImage(), fixtureFunctions(), Stated, Stats);
}

/// What the fixture's functions are stated to take and return, as their
/// source declares them.
void fill(StatedFunctions &Stated) {
  Stated.add(SaysWhether, prototype(Result::Integer, 1, {4, 4}));
  Stated.add(ReadsThird, prototype(Result::Integer, 8, {4, 4, 8}));
  Stated.add(MixesKinds, prototype(Result::Integer, 4, {4, -8, 4}));
  Stated.add(TakesSix, prototype(Result::Integer, 4, {4, 4, 4, 4, 4, 4}));
  Stated.add(TakesMore, prototype(Result::Nothing, 0, {8}, /*Variadic=*/true));
}

void expectHas(const std::string &Text, const char *Name,
               std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(Text, Name);
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part << "\n"
        << Text;
}

/// Where \p Function of \p A in \p F has its arguments, by their position
/// among the integer and the floating argument registers, in the register for
/// the address of a result or at the distance from the stack pointer, each
/// with its bytes, and what it returns: `i0:4 f1:8 [40]:8 ... -> i4`.
std::string spelled(Arch A, BinaryFormat F,
                    const std::optional<StatedFunction> &Function) {
  if (!Function)
    return "nothing stated";
  const TargetRegInfo &Target = getTargetRegInfo(A);
  const auto Integers = Target.integerArgumentLayout(F).Registers;
  const auto Floats = Target.floatingParamRegs(F);
  const auto Position = [](const auto &Registers, uint32_t At) {
    const auto *Found = llvm::find(Registers, At);
    return Found == Registers.end() ? std::string("result")
                                    : std::to_string(Found - Registers.begin());
  };
  std::string Text;
  for (const StatedArgument &Argument : Function->Arguments) {
    switch (Argument.In) {
    case StatedArgument::Place::IntegerRegister:
      Text += "i" + Position(Integers, Argument.At);
      break;
    case StatedArgument::Place::FloatingRegister:
      Text += "f" + Position(Floats, Argument.At);
      break;
    case StatedArgument::Place::Stack:
      Text += "[" + std::to_string(Argument.At) + "]";
      break;
    }
    Text += ":" + std::to_string(Argument.Bytes) + " ";
  }
  if (Function->Variadic)
    Text += "... ";
  Text += "-> ";
  switch (Function->Returns) {
  case Result::Unknown:
    return Text + "unknown";
  case Result::Nothing:
    return Text + "nothing";
  case Result::Integer:
    return Text + "i" + std::to_string(Function->ResultBytes);
  case Result::Floating:
    return Text + "f" + std::to_string(Function->ResultBytes);
  }
  return Text;
}

TypeRef recordOf(unsigned Bytes, NdRecordPassing Passing) {
  TypeRef Record = NdType::makeNamedRecord({}, static_cast<uint16_t>(Bytes));
  Record->Passing = Passing;
  return Record;
}

TEST(FastPrototype, SharedDeclarationsHaveIndependentReplacements) {
  StatedFunctions Table;
  auto Original = prototype(Result::Integer, 4, {8, -4, 8, 4, 8});
  std::string Label = "channel";
  Original.Arguments.front().Name = Label;
  Table.add(SaysWhether, Original);
  ASSERT_TRUE(Table.share(ReadsThird, SaysWhether));
  ASSERT_TRUE(Table.share(MixesKinds, ReadsThird));
  Label.front() = 'x';
  ASSERT_NE(Table.find(SaysWhether), nullptr);
  ASSERT_EQ(Table.find(ReadsThird), Table.find(SaysWhether));
  ASSERT_EQ(Table.find(MixesKinds), Table.find(SaysWhether));
  EXPECT_EQ(Table.find(ReadsThird)->Arguments.front().Name, "channel");

  const auto First = prototype(Result::Nothing, 0, {});
  const auto Second = prototype(Result::Floating, 8, {-4});
  Table.add(SaysWhether, First);
  Table.add(ReadsThird, Second);
  EXPECT_FALSE(Table.share(ReadsThird, SaysWhether));
  EXPECT_FALSE(Table.share(TakesSix, ReadsMore));
  EXPECT_FALSE(Table.share(InvalidVA, MixesKinds));
  EXPECT_FALSE(Table.share(TakesSix, InvalidVA));
  EXPECT_EQ(Table.size(), 3U);
  EXPECT_EQ(Table.find(TakesSix), nullptr);
  ASSERT_NE(Table.find(SaysWhether), nullptr);
  ASSERT_NE(Table.find(ReadsThird), nullptr);
  ASSERT_NE(Table.find(MixesKinds), nullptr);
  EXPECT_EQ(*Table.find(SaysWhether), First);
  EXPECT_EQ(*Table.find(ReadsThird), Second);
  Original.Arguments.front().Name = "channel";
  EXPECT_EQ(*Table.find(MixesKinds), Original);
  size_t Seen = 0;
  Table.forEach([&](va_t Entry, const StatedFunction &Function) {
    EXPECT_EQ(&Function, Table.find(Entry));
    ++Seen;
  });
  EXPECT_EQ(Seen, Table.size());
}

TEST(FastPrototype, DeclaredTypesArePlacedByTheConvention) {
  const auto Placed = [](Arch A, BinaryFormat F, const TypeRef &Returned,
                         std::vector<TypeRef> Parameters,
                         bool Variadic = false) {
    return spelled(A, F,
                   fast::statedFunction(A, F, Returned, Parameters, Variadic));
  };
  const auto Windows = [&](const TypeRef &Returned,
                           std::vector<TypeRef> Parameters,
                           bool Variadic = false) {
    return Placed(Arch::X64, BinaryFormat::COFF, Returned,
                  std::move(Parameters), Variadic);
  };
  const TypeRef Int = NdType::makeInt(4), Char = NdType::makeInt(1);
  const TypeRef Float = NdType::makeFloat(4), Double = NdType::makeFloat(8);
  const TypeRef Pointer = NdType::makePtr(), Void = NdType::makeVoid();
  const auto ByValue = NdRecordPassing::ByValue;
  const auto Microsoft = NdRecordPassing::Microsoft;

  // Each argument takes a position of both files.
  EXPECT_EQ(Windows(Int, {Int, Double, Pointer, Float, Char, Double}),
            "i0:4 f1:8 i2:8 f3:4 [40]:1 [48]:8 -> i4");
  EXPECT_EQ(Windows(Void, {}), "-> nothing");
  EXPECT_EQ(Windows(Float, {Pointer}, /*Variadic=*/true), "i0:8 ... -> f4");
  // Room for a result that no register holds is passed first, and returned.
  EXPECT_EQ(Windows(recordOf(24, ByValue), {Int}), "i0:8 i1:4 -> i8");
  EXPECT_EQ(Windows(recordOf(8, NdRecordPassing::ByReference), {Int}),
            "i0:8 i1:4 -> i8");
  EXPECT_EQ(Windows(recordOf(8, ByValue), {Int}), "i0:4 -> i8");
  // Where a small class that may be either is returned, no place is known.
  EXPECT_EQ(Windows(recordOf(8, Microsoft), {Int}), "nothing stated");
  // One that may be passed as the address of a copy takes the whole word.
  EXPECT_EQ(Windows(Void, {recordOf(4, ByValue), recordOf(4, Microsoft),
                           recordOf(12, ByValue)}),
            "i0:4 i1:8 i2:8 -> nothing");
  // A vector register holds what the route has no kind for.
  EXPECT_EQ(Windows(NdType::makeVector(Float, 4, 16), {Int}),
            "i0:4 -> unknown");

  EXPECT_EQ(Placed(Arch::X64, BinaryFormat::ELF, recordOf(24, ByValue),
                   {Int, Double, Pointer}),
            "i0:8 i1:4 f0:8 i2:8 -> i8");
  // AArch64 has a register of its own for the address of a result, which
  // the function does not return. Records of floats come back in registers.
  const TypeRef Long = NdType::makeInt(8);
  const auto AArch64 = [&](TypeRef Returned) {
    if (Returned->Kind == NdTypeKind::Struct)
      Returned->Passing = ByValue;
    return Placed(Arch::AArch64, BinaryFormat::ELF, Returned, {Int, Double});
  };
  EXPECT_EQ(AArch64(NdType::makeStruct({Long, Long, Long})),
            "iresult:8 i0:4 f0:8 -> nothing");
  EXPECT_EQ(AArch64(NdType::makeStruct({Double, Double, Double})),
            "i0:4 f0:8 -> unknown");
  EXPECT_EQ(AArch64(Long), "i0:4 f0:8 -> i8");
  // One whose members are not known may come back either way.
  EXPECT_EQ(AArch64(recordOf(24, ByValue)), "nothing stated");
}

// Code that is two functions at once can read only what both are given, and
// what it returns is what either says it does.
TEST(FastPrototype, OneCodeOfTwoFunctionsIsWhatBothAre) {
  const auto Both = [](const StatedFunction &A, const StatedFunction &B) {
    const std::string Text =
        spelled(Arch::X64, BinaryFormat::COFF, fast::statedOfBoth(A, B));
    EXPECT_EQ(Text,
              spelled(Arch::X64, BinaryFormat::COFF, fast::statedOfBoth(B, A)));
    return Text;
  };
  const StatedFunction Two = prototype(Result::Integer, 1, {4, 8});
  EXPECT_EQ(Both(Two, Two), "i0:4 i1:8 -> i1");
  EXPECT_EQ(Both(Two, prototype(Result::Nothing, 0, {8})), "i0:8 -> i1");
  EXPECT_EQ(Both(Two, prototype(Result::Integer, 4, {4, -8})), "i0:4 -> i4");
  EXPECT_EQ(Both(Two, prototype(Result::Floating, 8, {})), "-> unknown");
  EXPECT_EQ(Both(Two, prototype(Result::Unknown, 0, {4, 8})),
            "i0:4 i1:8 -> unknown");
  EXPECT_EQ(Both(Two, prototype(Result::Integer, 1, {8}, /*Variadic=*/true)),
            "i0:8 i1:8 -> i1");
  EXPECT_EQ(Both(prototype(Result::Integer, 1, {8, 8}, /*Variadic=*/true),
                 prototype(Result::Integer, 1, {8}, /*Variadic=*/true)),
            "i0:8 ... -> i1");
}

// A heading has the arguments and the result that are stated, as wide as
// they are, though the code reads none of some and more of others.
TEST(FastPrototype, SharedCodeKeepsOnlyCommonScalarTypes) {
  auto A = prototype(Result::Integer, 8, {8, 4});
  A.ResultPointer = A.Arguments[0].Pointer = A.Arguments[1].Signed = true;
  EXPECT_EQ(fast::statedOfBoth(A, A), A);
  auto B = A;
  B.ResultPointer = B.Arguments[0].Pointer = false;
  B.Arguments[1].Bytes = 8;
  auto Common = B;
  Common.Arguments[1].Signed = false;
  EXPECT_EQ(fast::statedOfBoth(A, B), Common);
  EXPECT_EQ(fast::statedOfBoth(B, A), Common);
  B = A;
  B.Returns = Result::Floating;
  EXPECT_EQ(fast::statedOfBoth(A, B).Returns, Result::Unknown);
  EXPECT_FALSE(fast::statedOfBoth(A, B).ResultPointer);
}

TEST(FastPrototype, AHeadingIsWhatIsStated) {
  StatedFunctions Stated;
  fill(Stated);
  fast::FastDecompileStats Stats;
  const std::string Text = decompile(&Stated, &Stats);
  expectHas(Text, "says_whether",
            {"uint8_t says_whether(uint32_t rcx, uint32_t rdx)",
             "return rcx == rdx;"});
  expectHas(Text, "reads_third",
            {"uint64_t reads_third(uint32_t rcx, uint32_t rdx, uint64_t r8)"});
  expectHas(Text, "mixes_kinds",
            {"uint32_t mixes_kinds(uint32_t rcx, double xmm1_0, uint32_t r8)"});
  expectHas(Text, "takes_six",
            {"uint32_t takes_six(uint32_t rcx, uint32_t rdx, uint32_t r8, "
             "uint32_t r9, uint32_t stack_28, uint32_t stack_30)"});
  expectHas(Text, "takes_more", {"void takes_more(void *rcx, ...)"});
  EXPECT_EQ(Stats.Contradicted, 0u);
  EXPECT_EQ(Text.find("their prototypes do not have"), std::string::npos);
}

// A call passes what the function called is stated to take, each argument as
// wide as it is: a word of the frame stored in part is no longer read whole.
TEST(FastPrototype, ACallPassesWhatIsStated) {
  StatedFunctions Stated;
  fill(Stated);
  const std::string Text = decompile(&Stated);
  expectHas(Text, "calls_six", {"return takes_six(1, 2, 3, 4, 5, 6);"});
  expectHas(Text, "calls_mixed", {"mixes_kinds(9, ", ", 7);"});
}

// Without a statement the code alone is read, as if no function had one.
TEST(FastPrototype, NothingStatedChangesNothing) {
  const StatedFunctions Empty;
  EXPECT_EQ(decompile(&Empty), decompile(nullptr));
  // One stated function leaves the headings of the others as they were.
  StatedFunctions One;
  One.add(SaysWhether, prototype(Result::Integer, 1, {4, 4}));
  const std::string With = decompile(&One), Without = decompile(nullptr);
  for (const char *Name : {"reads_third", "takes_six", "halves", "calls_more"})
    EXPECT_EQ(functionText(With, Name), functionText(Without, Name)) << Name;
  EXPECT_NE(functionText(With, "says_whether"),
            functionText(Without, "says_whether"));
}

// Code that reads an argument its prototype does not have was built from
// another declaration: the function is shown as its code reads, with its
// callers, and the text counts such functions.
TEST(FastPrototype, CodeThatReadsMoreIsShownAsItReads) {
  StatedFunctions Stated;
  Stated.add(ReadsMore, prototype(Result::Integer, 8, {8}));
  fast::FastDecompileStats Stats;
  const std::string Text = decompile(&Stated, &Stats);
  EXPECT_EQ(Stats.Contradicted, 1u);
  expectHas(Text, "reads_more",
            {"uint64_t reads_more(uint64_t rcx, uint64_t rdx)"});
  expectHas(Text, "calls_more", {"return reads_more(1, 2);"});
  EXPECT_NE(Text.find("1 functions read an argument their prototypes do not "
                      "have and are shown as their code reads"),
            std::string::npos)
      << Text;
}

// A function stated to return nothing is shown so, and so is one that only
// calls it. Where a caller reads what it left in the result register, it
// returns that all the same.
TEST(FastPrototype, NothingIsReturnedUnlessACallerReadsIt) {
  StatedFunctions Stated;
  Stated.add(SaysWhether, prototype(Result::Nothing, 0, {4, 4}));
  Stated.add(StoresAddress, prototype(Result::Nothing, 0, {8, 8}));
  const std::string Text = decompile(&Stated);
  expectHas(Text, "says_whether",
            {"void says_whether(uint32_t rcx, uint32_t rdx)"});
  EXPECT_EQ(functionText(Text, "says_whether").find("return "),
            std::string::npos)
      << Text;
  expectHas(
      Text, "reads_store",
      {"uint64_t v1 = stores_address(rcx, rdx);", "*(uint64_t *)rdx = v1;"});
  expectHas(Text, "stores_address", {"uint64_t stores_address("});
}

// A setcc after a call leaves the rest of the register as the call left it,
// which reads no result of it.
TEST(FastPrototype, AComparisonAfterACallReadsNoResult) {
  const std::string Text = decompile(openImage(), openFunctions(), nullptr);
  expectHas(Text, "leaves_address", {"void leaves_address("});
  expectHas(Text, "compares_after",
            {"    leaves_address(rcx, rdx);\n", "== 1;"});
  expectHas(Text, "steps_back", {"void steps_back(void *rcx)"});
  expectHas(Text, "sets_low", {"    steps_back(rcx);\n", "== 0;"});
}

// Every bit set over what a call left is a value of its own.
TEST(FastPrototype, AFixedValueReadsNoResult) {
  const std::string Text = decompile(openImage(), openFunctions(), nullptr);
  expectHas(Text, "fails_after",
            {"    leaves_address(rcx, rdx);\n", "return 0xffffffff;"});
}

// A function that names more registers than its flow has room for takes no
// argument it does not read.
TEST(FastPrototype, WideRegistersCrowdOutNoArgument) {
  const std::string Text = decompile(openImage(), openFunctions(), nullptr);
  expectHas(Text, "works_wide", {"void works_wide(void *rcx, void *rdx)"});
}

// Of the two registers a position has, the one written for the call has the
// argument, and a virtual call passes the object whose table it reads.
TEST(FastPrototype, APositionIsTheRegisterSetForTheCall) {
  const std::string Text = decompile(openImage(), openFunctions(), nullptr);
  expectHas(Text, "asks_object", {" asks_object(void *rcx)", "0x38))(rcx, 0)"});
  expectHas(Text, "asks_member", {"0x78))(", ", xmm1_0, "});
  expectHas(Text, "hands_on", {"0x58))(rcx, rdx, 0)"});
  // Also where the object was put in its register before the block.
  EXPECT_EQ(functionText(Text, "asks_kept").find("0x18))()"), std::string::npos)
      << Text;
}

// A function passes on what it was passed: of a position's two registers the
// one it is stated to take, and at another position nothing.
TEST(FastPrototype, NothingUnstatedIsPassedOn) {
  StatedFunctions Stated;
  Stated.add(HandsOn, prototype(Result::Nothing, 0, {8, -4}));
  Stated.add(AsksMember, prototype(Result::Nothing, 0, {8, -4}));
  fast::FastDecompileStats Stats;
  std::string Text = decompile(openImage(), openFunctions(), &Stated, &Stats);
  EXPECT_EQ(Stats.Contradicted, 0u);
  expectHas(Text, "hands_on", {"void hands_on(", "0x58))(rcx, xmm1_0, 0)"});
  expectHas(Text, "asks_member", {"void asks_member("});

  StatedFunctions Fewer;
  Fewer.add(HandsOn, prototype(Result::Nothing, 0, {8}));
  Text = decompile(openImage(), openFunctions(), &Fewer, &Stats);
  EXPECT_EQ(Stats.Contradicted, 0u);
  expectHas(Text, "hands_on",
            {"void hands_on(void *rcx)", "0x58))(rcx, /* r8 */ 0)"});
}

// What a function stated to return nothing leaves in the result registers is
// no result: not where it wrote one of them on some of its ways only, nor
// where another function hands it back.
TEST(FastPrototype, WhatIsLeftByNothingIsNoResult) {
  StatedFunctions Stated;
  Stated.add(MayScale, prototype(Result::Nothing, 0, {8, 8}));
  fast::FastDecompileStats Stats;
  const std::string Text =
      decompile(openImage(), openFunctions(), &Stated, &Stats);
  EXPECT_EQ(Stats.Contradicted, 0u);
  expectHas(Text, "may_scale", {"void may_scale("});
  expectHas(Text, "jumps_to_scale", {"void jumps_to_scale("});
}

// Nor is it one where a caller only comes to its return with it, whatever
// that caller is stated to return. A caller that hands it back on one of its
// ways returns nothing either, whatever it leaves on another.
TEST(FastPrototype, WhatNoInstructionReadsIsNoResult) {
  StatedFunctions Stated;
  Stated.add(LeavesAddress, prototype(Result::Nothing, 0, {8, 8}));
  Stated.add(TurnsOver, prototype(Result::Nothing, 0, {8}));
  std::string Text = decompile(openImage(), openFunctions(), &Stated);
  expectHas(Text, "leaves_address", {"void leaves_address("});
  expectHas(Text, "clears_after", {"void clears_after("});
  expectHas(Text, "turns_over", {"void turns_over("});
  expectHas(Text, "either_way", {"void either_way("});
  Stated.add(ClearsAfter, prototype(Result::Integer, 4, {8, 8}));
  Text = decompile(openImage(), openFunctions(), &Stated);
  expectHas(Text, "leaves_address", {"void leaves_address("});
}

// Nor where a caller may pass it on, in a register both a result and an
// argument have, to a function nothing is known of.
TEST(FastPrototype, WhatMayBePassedOnIsNoResult) {
  const TypeRef Pointer = NdType::makePtr();
  const auto Told = fast::statedFunction(
      Arch::AArch64, BinaryFormat::ELF, NdType::makeVoid(), {Pointer, Pointer});
  ASSERT_TRUE(Told.has_value());
  StatedFunctions Stated;
  Stated.add(LeavesFirst, *Told);
  const std::vector<std::pair<va_t, std::string>> Functions = {
      {LeavesFirst, "leaves_first"}, {PassesFirst, "passes_first"}};
  expectHas(decompile(sharedRegisterImage(), Functions, &Stated),
            "leaves_first", {"void leaves_first("});
}

// What a caller finds in the second result register is a result only of a
// function that may return one there: not of one that leaves the register
// alone, nor of one whose stated result the first register holds.
TEST(FastPrototype, WhatLiesBesideAResultIsNone) {
  StatedFunctions Stated;
  Stated.add(TurnsOver, prototype(Result::Integer, 8, {8}));
  const std::string Text = decompile(openImage(), openFunctions(), &Stated);
  expectHas(Text, "counts_up", {"void counts_up("});
  expectHas(Text, "keeps_beside", {"    counts_up("});
  expectHas(Text, "turns_over", {"uint64_t turns_over("});
  EXPECT_EQ(Text.find("__second_result"), std::string::npos) << Text;
}

// A number stated to be returned is, and one passed in a floating register
// is no integer argument of the same position.
TEST(FastPrototype, AFloatingResultIsANumber) {
  StatedFunctions Stated;
  Stated.add(Halves, prototype(Result::Floating, 4, {-4}));
  expectHas(decompile(&Stated), "halves", {"float halves(", "* 0.5f"});
  EXPECT_EQ(functionText(decompile(nullptr), "halves").find("float halves("),
            std::string::npos);
}

// An entry or a slot is stated once: the later statement replaces the first.
// A statement of a place the convention does not pass arguments in says
// nothing the route could use, and the code is read instead.
TEST(FastPrototype, AStatementTheConventionDoesNotFitIsNotUsed) {
  StatedFunctions Stated;
  Stated.add(SaysWhether, prototype(Result::Nothing, 0, {8}));
  Stated.add(SaysWhether, prototype(Result::Integer, 1, {4, 4}));
  EXPECT_EQ(Stated.size(), 1u);
  ASSERT_NE(Stated.find(SaysWhether), nullptr);
  EXPECT_EQ(Stated.find(SaysWhether)->ResultBytes, 1);
  EXPECT_EQ(Stated.find(ReadsThird), nullptr);
  StatedFunction Odd = prototype(Result::Integer, 8, {8});
  Odd.Arguments[0].At = getTargetRegInfo(Arch::X64).StackPointer;
  StatedFunctions Misplaced;
  Misplaced.add(ReadsThird, Odd);
  EXPECT_EQ(functionText(decompile(&Misplaced), "reads_third"),
            functionText(decompile(nullptr), "reads_third"));
}

TEST(FastPrototype, AStatedStubDoesNotChangeItsImportSlot) {
  // Send the same two numbers to a stub and through its slot. Only the
  // direct call can use a prototype stated for the stub itself.
  constexpr uint8_t Code[] = {
      0xbf, 7,    0,    0,    0, 0xbe, 9,    0, 0, 0, // edi = 7, esi = 9
      0xe8, 18,   0,    0,    0, 0xc3,                // call stub; ret
      0xbf, 7,    0,    0,    0, 0xbe, 9,    0, 0, 0, // edi = 7, esi = 9
      0xff, 0x15, 0xe0, 0x1f, 0, 0,    0xc3,          // call [slot]; ret
      0xff, 0x25, 0xd9, 0x1f, 0, 0};                  // jmp [slot]
  constexpr va_t Direct = 0x401000, Through = Direct + 16, Stub = Direct + 33;
  constexpr va_t Slot = 0x403000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Direct;
  fasttest::mapBytes(Image, ".text", Direct,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  constexpr uint8_t Data[8] = {};
  fasttest::mapBytes(Image, ".got", Slot, SegmentFlags::Readable,
                     std::begin(Data), std::end(Data));
  fasttest::bindImport(Image, "abs", Slot);
  ASSERT_TRUE(Image.recordImportStub(Stub, 0));
  const std::vector<std::pair<va_t, std::string>> Entries = {
      {Direct, "by_name"}, {Through, "by_slot"}};
  StatedFunctions Stated;
  const auto Int = NdType::makeInt(4);
  auto Signature =
      fast::statedFunction(Image.Arch, Image.Format, Int, {Int, Int});
  ASSERT_TRUE(Signature);
  Stated.add(Stub, *Signature);
  for (bool Override : {false, true}) {
    SCOPED_TRACE(Override);
    const fast::FastViewReader Reader(Image, Entries,
                                      Override ? &Stated : nullptr);
    for (va_t At : {Through, Direct, Through, Direct}) {
      SCOPED_TRACE(At);
      fast::FastDecompileOutput Local;
      if (auto Error = Reader.readLocal(At, Local))
        FAIL() << llvm::toString(std::move(Error));
      ASSERT_EQ(Local.Functions.size(), 1u);
      const auto &Text = Local.Functions.front().Text;
      const char *Expected = Override && At == Direct ? "abs(7, 9)" : "abs(7)";
      EXPECT_NE(Text.find(Expected), std::string::npos) << Text;
      auto Page = Reader.preview(At);
      ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
      ASSERT_TRUE(Page->has_value());
      EXPECT_EQ((**Page).Text, Text);
    }
  }
}

TEST(FastPrototype, RepeatedLocalReadsUseOnlyTheStatedFacts) {
  StatedFunctions Stated;
  fill(Stated);
  Stated.add(ReadsMore, prototype(Result::Integer, 8, {8}));
  Stated.add(StoresAddress, prototype(Result::Nothing, 0, {8, 8}));
  const BinaryImage Image = fixtureImage();
  const auto Functions = fixtureFunctions();
  const fast::FastViewReader Reader(Image, Functions, &Stated);
  fast::FastDecompileOutput Local;
  for (const auto &[Entry, Name] : Functions) {
    SCOPED_TRACE(Name);
    fast::FastDecompileOutput Once;
    auto Failure = fast::fastDecompileFunction(Image, Functions, Entry, Once,
                                               nullptr, nullptr, &Stated);
    ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
    ASSERT_EQ(Once.Functions.size(), 1u);
    // Interleaving exact and local reads must not retain any inferred facts.
    auto Page = Reader.read(Entry);
    ASSERT_TRUE(bool(Page)) << llvm::toString(Page.takeError());
    Failure = Reader.readLocal(Entry, Local);
    ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
    ASSERT_EQ(Local.Functions.size(), 1u);
    const auto &Want = Once.Functions.front();
    const auto &Got = Local.Functions.front();
    EXPECT_EQ(Got.Entry, Entry);
    EXPECT_EQ(Got.Text, Want.Text);
    EXPECT_EQ(Got.Lines, Want.Lines);
    EXPECT_EQ(Got.Instructions, Want.Instructions);
    EXPECT_EQ(Got.LeftOut, Want.LeftOut);
  }
  EXPECT_NE(llvm::toString(Reader.readLocal(ReadsMore + 1, Local))
                .find("no listed function"),
            std::string::npos);
  EXPECT_TRUE(Local.Functions.empty());
}

TEST(FastPrototype, ConcurrentLocalReadsKeepTheirOwnDeclarations) {
  const BinaryImage Image = fixtureImage();
  const auto Functions = fixtureFunctions();
  StatedFunctions Stated;
  fill(Stated);
  Stated.add(ReadsMore, prototype(Result::Integer, 8, {8}));
  Stated.add(StoresAddress, prototype(Result::Nothing, 0, {8, 8}));
  fast::FastDecompileOutput Body, Caller;
  auto Failure = fast::fastDecompileFunction(Image, Functions, ReadsMore, Body,
                                             nullptr, nullptr, &Stated);
  ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
  Failure = fast::fastDecompileFunction(Image, Functions, CallsMore, Caller,
                                        nullptr, nullptr, &Stated);
  ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
  ASSERT_EQ(Body.Functions.size(), 1u);
  ASSERT_EQ(Caller.Functions.size(), 1u);

  // A misplaced argument on the caller, repeated declarations and
  // thousands of other entries must not affect either function.
  StatedFunction Odd = prototype(Result::Integer, 8, {8});
  Odd.Arguments[0].At = getTargetRegInfo(Arch::X64).StackPointer;
  Stated.add(CallsMore, Odd);
  Stated.add(ReadsMore, prototype(Result::Nothing, 0, {8, 8}));
  Stated.add(ReadsMore, prototype(Result::Integer, 8, {8}));
  for (va_t I = 0; I != 2048; ++I)
    Stated.add(Base + 0x4000 + I * 16, prototype(Result::Integer, 4, {4}));
  const fast::FastViewReader Reader(Image, fixtureFunctions(), &Stated);
  fast::FastDecompileOutput ReadBody, ReadCaller;
  auto First = std::async(std::launch::async, [&] {
    return Reader.readLocal(ReadsMore, ReadBody);
  });
  auto Second = std::async(std::launch::async, [&] {
    return Reader.readLocal(CallsMore, ReadCaller);
  });
  Failure = llvm::joinErrors(First.get(), Second.get());
  ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
  ASSERT_EQ(ReadBody.Functions.size(), 1u);
  ASSERT_EQ(ReadCaller.Functions.size(), 1u);
  EXPECT_EQ(ReadBody.Functions.front().Text, Body.Functions.front().Text);
  EXPECT_EQ(ReadCaller.Functions.front().Text, Caller.Functions.front().Text);
}

TEST(FastPrototype, KernelWarnPrintkRetainsItsFormatAndArguments) {
  constexpr va_t Entry = 0x401000;
  uint8_t Code[64]{};
  size_t Offset = 0;
  for (uint32_t Word : {0xa9bf7bfdu, // stp x29, x30, [sp, #-16]!
                        0x10000120u, // adr x0, .+36
                        0x528000e1u, // mov w1, #7
                        0x94000005u, // bl .+20
                        0x52800000u, // mov w0, #0 (no result forwarded)
                        0xa8c17bfdu, // ldp x29, x30, [sp], #16
                        0xd65f03c0u, 0xd503201fu, 0x52800120u, 0xd65f03c0u}) {
    writeLE<uint32_t>(Code + Offset, Word);
    Offset += 4;
  }
  constexpr char Pool[] = "ready \"%d\"\n\0next";
  std::copy(std::begin(Pool), std::end(Pool), Code + Offset);
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedData.emplace_back(Entry + Offset, sizeof(Pool));
  Kernel->RoutineABIs.emplace(Entry + 32, AArch64LinuxRoutineABI::WarnPrintk);
  Image.AArch64LinuxKernel = Kernel;
  const auto Render = [&] {
    return fasttest::decompile(
        Image, {{Entry, "report"}, {Entry + 32, "__warn_printk"}});
  };
  const auto Source = Render();
  expectHas(Source, "__warn_printk", {"void __warn_printk(", "..."});
  expectHas(Source, "report", {R"c(__warn_printk("ready \"%d\"\n", 7))c"});
  Image.BytePatchRanges.emplace_back(Entry + Offset, 1);
  const auto Edited = Render();
  EXPECT_EQ(Edited.find("ready"), std::string::npos) << Edited;
}

TEST(FastPrototype, KernelDefaultsYieldToDeclarationsAndPatches) {
  constexpr va_t Entry = 0x401000;
  // mov w0, #7; ret. Writing w0 is compatible with a void function.
  const uint8_t Code[]{0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.Base = 0x400000;
  Image.Entry = Entry;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const auto Render = [&](const StatedFunctions *Declarations = nullptr) {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    llvm::Error Failure = fast::fastDecompile(Image, {{Entry, "schedule"}}, OS,
                                              nullptr, nullptr, Declarations);
    EXPECT_FALSE(static_cast<bool>(Failure));
    llvm::consumeError(std::move(Failure));
    return Text;
  };
  const auto Plain = Render();
  ASSERT_NE(Plain.find("return "), std::string::npos) << Plain;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->RoutineABIs.emplace(Entry, AArch64LinuxRoutineABI::VoidFunction);
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Default = Render();
  EXPECT_NE(Default.find("void schedule("), std::string::npos) << Default;
  EXPECT_EQ(Default.find("return "), std::string::npos) << Default;

  StatedFunctions User;
  StatedFunction Signature;
  Signature.Returns = Result::Integer;
  Signature.ResultBytes = 4;
  User.add(Entry, Signature);
  const auto Declared = Render(&User);
  EXPECT_NE(Declared.find("uint32_t schedule("), std::string::npos) << Declared;
  StatedArgument Unsupported;
  Unsupported.Bytes = 8;
  Unsupported.At = getTargetRegInfo(Arch::AArch64).StackPointer;
  Signature.Arguments.push_back(Unsupported);
  User.add(Entry, std::move(Signature));
  EXPECT_EQ(Render(&User), Plain);
  Image.BytePatchRanges.emplace_back(Entry, 4);
  EXPECT_EQ(Render(), Plain);

  // The body does not read x1. Its declared incoming pointer remains a
  // pointer even without a single observed dereference. User input wins.
  Image.BytePatchRanges.clear();
  auto Typed = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {4, true, false};
  D.Parameters = {{{4, true, false}, "count"}, {{8, false, true}, "dst"}};
  Typed->ScalarDefinitions.emplace_back(Entry, std::move(D));
  Image.AArch64LinuxKernel = std::move(Typed);
  const auto WithTypes = Render();
  EXPECT_NE(WithTypes.find("void *x1 /* dst */"), std::string::npos)
      << WithTypes;
  EXPECT_EQ(Render(&User), Plain);
  Image.BytePatchRanges.emplace_back(Entry, 4);
  EXPECT_EQ(Render(), Plain);

  // A CFI jump and its body share the default but keep separate entries.
  // Patching the branch breaks that proof even when the body is untouched.
  Image.BytePatchRanges.clear();
  auto Paired = std::make_shared<AArch64LinuxKernelMetadata>();
  constexpr va_t Slot = Entry + 16;
  Paired->ScalarDefinitions.emplace_back(
      Slot, Image.AArch64LinuxKernel->ScalarDefinitions.front().second);
  Paired->ScalarForwarders.emplace_back(Entry, Slot);
  Image.AArch64LinuxKernel = std::move(Paired);
  ASSERT_TRUE(linuxKernelScalarSignature(Image, Entry));
  EXPECT_EQ(Render(), WithTypes);
  EXPECT_EQ(Render(&User), Plain);
  Image.BytePatchRanges.emplace_back(Slot, 4);
  EXPECT_FALSE(linuxKernelScalarSignature(Image, Entry));
  EXPECT_EQ(Render(), Plain);
}

TEST(FastPrototype, KernelReadersKeepDirectAndForwardedDeclarationsSeparate) {
  constexpr va_t Entry = 0x401000;
  constexpr va_t Local = Entry + 8, Slot = Entry + 16, Unnamed = Entry + 24;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = Entry;
  const uint8_t Code[]{// Each body sets w0 to 7 and returns.
                       0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
                       0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
                       0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
                       0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6};
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "first"}, {Local, "impl"}, {Slot, "slot"}, {Unnamed, "last"}};
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {4, true, false};
  D.Parameters = {{{4, true, false}, "count"}, {{8, false, true}, "buffer"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, D);
  D.Parameters.back().Name = "a_long_name_borrowed_from_the_image";
  Kernel->ScalarDefinitions.emplace_back(Slot, D);
  Kernel->ScalarForwarders.emplace_back(Local, Slot);
  Image.AArch64LinuxKernel = std::move(Kernel);

  StatedFunctions User;
  StatedFunction Override;
  Override.Returns = Result::Integer;
  Override.ResultBytes = 4;
  User.add(Local, Override);
  const auto Check = [&](const StatedFunctions *Decls, bool Patched) {
    const fast::FastViewReader Reader(Image, Functions, Decls);
    for (auto At : {Local, Unnamed, Entry, Slot, Local}) {
      SCOPED_TRACE(At);
      fast::FastDecompileOutput Standalone;
      ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunction(
          Image, Functions, At, Standalone, nullptr, nullptr, Decls)));
      ASSERT_EQ(Standalone.Functions.size(), 1u);
      const auto &Want = Standalone.Functions.front();
      fast::FastDecompileOutput Actual;
      auto LocalError = Reader.readLocal(At, Actual);
      ASSERT_FALSE(bool(LocalError)) << llvm::toString(std::move(LocalError));
      ASSERT_EQ(Actual.Functions.size(), 1u);
      EXPECT_EQ(Actual.Functions.front().Text, Want.Text);
      EXPECT_EQ(Actual.Functions.front().Instructions, Want.Instructions);
      EXPECT_EQ(Want.Text.find("/* buffer */") != std::string::npos,
                !Patched && At == Entry);
      EXPECT_EQ(Want.Text.find("/* a_long_name_borrowed_from_the_image */") !=
                    std::string::npos,
                !Patched && (At == Slot || (At == Local && !Decls)));
    }
  };
  Check(nullptr, false);
  Check(&User, false);
  Image.BytePatchRanges.emplace_back(Slot, 4);
  Check(nullptr, true);
}

TEST(FastPrototype, KernelVoidResultDoesNotInventAnInputAtAJoin) {
  constexpr va_t Entry = 0x401000;
  const uint8_t Code[]{
      // mrs x9, tpidr_el1; cbz w9, done; mov w0, #7; done: ret
      0x89, 0xd0, 0x38, 0xd5, 0x49, 0x00, 0x00, 0x34, 0xe0, 0x00, 0x80, 0x52,
      0xc0, 0x03, 0x5f, 0xd6,
      // Reading the incoming w0 in the condition is independent evidence.
      0xe9, 0x03, 0x00, 0x2a, 0x49, 0x00, 0x00, 0x34, 0xe0, 0x00, 0x80, 0x52,
      0xc0, 0x03, 0x5f, 0xd6,
      // mov w0, #69; bl maybe_set; add w0, w0, #1; ret
      0xa0, 0x08, 0x80, 0x52, 0xf7, 0xff, 0xff, 0x97, 0x00, 0x04, 0x00, 0x11,
      0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  for (va_t At : {Entry, Entry + 16})
    Kernel->ScalarDefinitions.emplace_back(At, types::BTFScalarDefinition{});
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Void = fasttest::decompile(
      Image, {{Entry, "maybe_set"}, {Entry + 16, "tests_input"}});
  expectHas(Void, "maybe_set", {"void maybe_set()"});
  EXPECT_EQ(functionText(Void, "maybe_set").find("return "), std::string::npos)
      << Void;
  expectHas(Void, "tests_input", {"tests_input(uint64_t x0)"});

  // The same declaration must give way when a caller uses the return.
  const auto Used = fasttest::decompile(
      Image, {{Entry, "maybe_set"}, {Entry + 32, "uses_result"}});
  expectHas(Used, "maybe_set", {"maybe_set(uint64_t x0)", "return x0;"});
  expectHas(Used, "uses_result", {"maybe_set(0x45)"});
}

TEST(FastPrototype, ConditionalKernelCallKeepsOnlyObservedInputs) {
  constexpr va_t Entry = 0x401000, Maybe = Entry + 32, Notify = Entry + 56;
  constexpr uint32_t Discard = 0x528000a0, ReadThread = 0xd538d089;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "invoke"}, {Maybe, "maybe_notify"}, {Notify, "notify"}};
  const auto Fixture = [&](uint32_t After, uint32_t Test) {
    uint8_t Code[64]{};
    size_t Offset = 0;
    for (uint32_t W :
         {// Save, set w0, call maybe_notify, use or replace w0, restore.
          0xa9bf7bfdu, 0x528008a0u, 0x94000006u, After, 0xa8c17bfdu,
          0xd65f03c0u, 0xd503201fu, 0xd503201fu,
          // The branch may leave incoming x0 untouched.
          // Save, read tpidr_el1 (or w0), cbz w9,done, bl notify, restore.
          0xa9bf7bfdu, Test, 0x34000049u, 0x94000003u, 0xa8c17bfdu, 0xd65f03c0u,
          0x528000e0u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, W);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->ScalarDefinitions.emplace_back(Notify,
                                           types::BTFScalarDefinition{});
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  auto Image = Fixture(Discard, ReadThread);
  const auto Ignored = fasttest::decompile(Image, Functions);
  expectHas(Ignored, "invoke", {"maybe_notify();"});
  expectHas(Ignored, "maybe_notify", {"void maybe_notify()", "notify();"});
  for (auto Action : {0x11000400u, 0xd503201fu}) {
    auto Used = fasttest::decompile(Fixture(Action, ReadThread), Functions);
    expectHas(Used, "invoke", {"maybe_notify(0x45)"});
  }
  auto Tested = fasttest::decompile(Fixture(Discard, 0x2a0003e9u), Functions);
  expectHas(Tested, "invoke", {"maybe_notify(0x45)"});
  auto Open =
      fasttest::decompile(Image, {{Maybe, "maybe_notify"}, {Notify, "notify"}});
  expectHas(Open, "maybe_notify", {"maybe_notify(uint64_t x0)"});
  Image.Exports.push_back({"maybe_notify", 0, Maybe});
  expectHas(fasttest::decompile(Image, Functions), "invoke",
            {"maybe_notify(0x45)"});
  Image.Exports.clear();
  auto Held = Fixture(Discard, ReadThread);
  uint8_t Pointer[8];
  writeLE<uint64_t>(Pointer, Maybe);
  fasttest::mapBytes(Held, ".data", Entry + 0x1000, SegmentFlags::Readable,
                     std::begin(Pointer), std::end(Pointer));
  expectHas(fasttest::decompile(Held, Functions), "invoke",
            {"maybe_notify(0x45)"});

  // Bytes outside a readable section in a mixed mapping must not
  // complete its trailing partial word into a function pointer.
  auto Mixed = Fixture(Discard, ReadThread);
  uint8_t Table[16]{};
  writeLE<uint64_t>(Table + 8, Maybe);
  fasttest::mapBytes(Mixed, ".rodata", Entry + 0x1000, SegmentFlags::Readable,
                     std::begin(Table), std::end(Table));
  Mixed.Segments.back().Flags =
      SegmentFlags::Readable | SegmentFlags::Executable;
  auto &Section = Mixed.Sections.back();
  Section.Size = Section.FileSz = 12;
  expectHas(fasttest::decompile(Mixed, Functions), "invoke",
            {"maybe_notify();"});
  Section.Size = Section.FileSz = sizeof(Table);
  expectHas(fasttest::decompile(Mixed, Functions), "invoke",
            {"maybe_notify(0x45)"});

  auto Relocated = Fixture(Discard, ReadThread);
  Relocated.Base = Entry;
  RelocationEntry Relative;
  Relative.Address = Entry + 0x1000;
  Relative.Addend = Maybe - Entry;
  Relocated.Relocations.push_back(Relative);
  expectHas(fasttest::decompile(Relocated, Functions), "invoke",
            {"maybe_notify(0x45)"});
  Relocated.Relocations.front().Addend += 4;
  expectHas(fasttest::decompile(Relocated, Functions), "invoke",
            {"maybe_notify();"});

  StatedFunctions User;
  StatedFunction Override;
  Override.Returns = Result::Integer;
  Override.ResultBytes = 8;
  StatedArgument Argument;
  Argument.Bytes = 8;
  Argument.At = getTargetRegInfo(Arch::AArch64)
                    .integerArgumentLayout(BinaryFormat::Raw)
                    .Registers[0];
  Override.Arguments.push_back(Argument);
  User.add(Maybe, std::move(Override));
  std::string Explicit;
  llvm::raw_string_ostream OS(Explicit);
  llvm::Error Error =
      fast::fastDecompile(Image, Functions, OS, nullptr, nullptr, &User);
  EXPECT_FALSE(static_cast<bool>(Error));
  llvm::consumeError(std::move(Error));
  expectHas(Explicit, "invoke", {"maybe_notify(0x45)"});
  Image.BytePatchRanges.emplace_back(Maybe, 4);
  expectHas(fasttest::decompile(Image, Functions), "invoke",
            {"maybe_notify(0x45)"});
}

TEST(FastPrototype, KernelVoidPathThroughTerminalCallsNeedsAnAnchor) {
  constexpr va_t Notify = 0x401000, Value = Notify + 8, Bridge = Notify + 16,
                 Dispatch = Notify + 20, Read = Notify + 32;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Notify, "notify"},
      {Value, "value"},
      {Bridge, "bridge"},
      {Dispatch, "dispatch"}};
  const auto Fixture = [&](uint32_t Transfer, bool DeclaredVoid) {
    uint8_t Code[44]{};
    size_t Offset = 0;
    for (uint32_t W : {// notify and value both leave constants in w0.
                       0x528000e0u, 0xd65f03c0u, 0x52800120u, 0xd65f03c0u,
                       // bridge transfers to notify or back to dispatch.
                       Transfer,
                       // dispatch: cbz w0,other; b bridge; other: b value
                       0x34000040u, 0x17fffffeu, 0x17fffffbu,
                       // read: bl dispatch; add w0,w0,#1; ret
                       0x97fffffdu, 0x11000400u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, W);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Read;
    // The exported entry may have callers outside the recursive pair.
    Image.Exports.push_back({"dispatch", 0, Dispatch, false});
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Notify,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition Scalar;
    Scalar.Result = {4, false, false};
    Kernel->ScalarDefinitions.emplace_back(
        Notify, DeclaredVoid ? types::BTFScalarDefinition{} : Scalar);
    Kernel->ScalarDefinitions.emplace_back(Value, Scalar);
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  constexpr uint32_t ToNotify = 0x17fffffc;
  auto Image = Fixture(ToNotify, true);
  const auto Ignored = fasttest::decompile(Image, Functions);
  expectHas(Ignored, "dispatch", {"void dispatch(", "bridge();", "value();"});
  expectHas(Ignored, "bridge", {"void bridge(", "notify();"});
  auto WithReader = Functions;
  WithReader.emplace_back(Read, "read_result");
  auto Used = fasttest::decompile(Image, WithReader);
  expectHas(Used, "read_result", {"dispatch(", "+ 1"});
  expectHas(Used, "bridge", {"return notify();"});
  for (const auto &Other :
       {Fixture(ToNotify, false), Fixture(0x14000001u, true)}) {
    auto Kept = fasttest::decompile(Other, Functions);
    expectHas(Kept, "dispatch", {"return value();"});
  }
}

TEST(FastPrototype, KernelTailResultFollowsTheFinalCalleeType) {
  constexpr va_t Source = 0x401000, Bridge = Source + 16, Adapter = Bridge + 16,
                 Reader = Adapter + 16;
  constexpr uint32_t Nop = 0xd503201f, Ret = 0xd65f03c0;
  uint8_t Code[64]{};
  size_t Offset = 0;
  for (uint32_t Word :
       {// source: nop; nop; nop; ret
        Nop, Nop, Nop, Ret,
        // bridge: b source
        0x17fffffcu, Ret, Nop, Ret,
        // adapter: cbz w19,other; b bridge; other: mov w0,#7; ret
        0x34000053u, 0x17fffffbu, 0x528000e0u, Ret,
        // consume: bl adapter; add w0,w0,#1; nop; ret
        0x97fffffcu, 0x11000400u, Nop, Ret}) {
    writeLE<uint32_t>(Code + Offset, Word);
    Offset += 4;
  }
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Reader;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Source,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->ScalarDefinitions.emplace_back(Source, types::BTFScalarDefinition{});
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text = fasttest::decompile(Image, {{Source, "source"},
                                                {Bridge, "bridge"},
                                                {Adapter, "adapter"},
                                                {Reader, "consume"}});
  // The read in consume establishes a result for both adapter and bridge.
  // Only source has no result. Its final x0 is still a physical value.
  expectHas(Text, "source", {"void source()"});
  expectHas(Text, "bridge",
            {"uint32_t bridge()", "return (source(), __left_by_call(x0));"});
  expectHas(Text, "adapter", {"return bridge();", "return 7;"});
  expectHas(Text, "consume", {"adapter()", "+ 1"});
}

TEST(FastPrototype, PointerResultNeedsTheReturnedAddressAndAFullWrite) {
  constexpr va_t Entry = 0x401000, Reader = Entry + 8;
  constexpr uint32_t Load = 0xf9400400, Field = 0xb9400400, Nop = 0xd503201f;
  const auto Decode = [&](uint32_t Result, uint32_t Before, uint32_t Use,
                          bool Kernel = true, bool Patched = false,
                          bool Unsigned = false) {
    uint8_t Code[24]{};
    size_t Off = 0;
    for (uint32_t Word : {// fetch: ldr x0,[x0,#8]; ret
                          Result, 0xd65f03c0u,
                          // visit: bl fetch; nop; ldr w0,[x0,#4]; ret
                          0x97fffffeu, Before, Use, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Off, Word);
      Off += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Reader;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    if (Kernel) {
      auto Metadata = std::make_shared<AArch64LinuxKernelMetadata>();
      if (Unsigned) {
        types::BTFScalarDefinition D;
        D.Result = {8, false, false};
        D.Parameters = {{{8, false, true}, "slot"}};
        Metadata->ScalarDefinitions.emplace_back(Entry, std::move(D));
      }
      Image.AArch64LinuxKernel = std::move(Metadata);
    }
    if (Patched)
      Image.BytePatchRanges.emplace_back(Reader + 8, 4);
    return fasttest::decompile(Image, {{Entry, "fetch"}, {Reader, "visit"}});
  };
  for (uint32_t Use : {Field, 0xb9400000u, 0xb9000001u}) {
    const auto Pointer = Decode(Load, Nop, Use);
    EXPECT_NE(Pointer.find("void *fetch("), std::string::npos) << Pointer;
    expectHas(Pointer, "visit", {"(uint64_t)fetch("});
  }
  // A displacement alone, an index into another object, a truncation,
  // an explicit type and an edited body all leave the integer view.
  for (const auto &Value :
       {Decode(Load, Nop, 0x91001000), Decode(Load, Nop, 0xb8607820),
        Decode(Load, 0x2a0003e0, Field), Decode(Load, Nop, Field, false),
        Decode(Load, Nop, Field, true, true),
        Decode(Load, Nop, Field, true, false, true)})
    expectHas(Value, "fetch", {"uint64_t fetch("});
  expectHas(Decode(Field, Nop, Field), "fetch", {"uint32_t fetch("});
}

TEST(FastPrototype, RecursiveIntegerResultCanAlsoBeUsedAsAnAddress) {
  // Some alternatives of an evaluator compute with a nested result.
  // One client that dereferences the output cannot speak for all of them.
  constexpr va_t Entry = 0x401000, Visit = Entry + 40;
  uint8_t Code[60]{};
  size_t Offset = 0;
  for (uint32_t Word :
       {// evaluate: stp x29,x30,[sp,#-16]!; mov x29,sp
        0xa9bf7bfdu, 0x910003fdu,
        // cbz x0,base; sub x0,x0,#1; bl evaluate
        0xb40000a0u, 0xd1000400u, 0x97fffffcu,
        // neg x0,x0; b done; base: ldr x0,[x1]
        0xcb0003e0u, 0x14000002u, 0xf9400020u,
        // done: ldp x29,x30,[sp],#16; ret
        0xa8c17bfdu, 0xd65f03c0u,
        // visit: save link; bl evaluate; ldr w0,[x0]; restore; ret
        0xa9bf7bfdu, 0x97fffff5u, 0xb9400000u, 0xa8c17bfdu, 0xd65f03c0u}) {
    writeLE<uint32_t>(Code + Offset, Word);
    Offset += 4;
  }
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Visit;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto Text =
      fasttest::decompile(Image, {{Entry, "evaluate"}, {Visit, "visit"}});
  expectHas(Text, "evaluate", {"uint64_t evaluate(", "evaluate("});
  expectHas(Text, "visit", {"evaluate("});
}

TEST(FastPrototype, KernelCheckedStatusSurvivesAnUnusedCall) {
  constexpr va_t Source = 0x401000, Verify = Source + 8, Caller = Verify + 16;
  const auto Decode = [&](uint32_t Success, bool Patched = false,
                          bool DeclaredVoid = false, bool Raw = false) {
    uint8_t Code[36]{};
    size_t Offset = 0;
    for (uint32_t Word :
         {// status: ldr w0,[x19]; ret
          0xb9400260u, 0xd65f03c0u,
          // verify: bl status; cbnz w0,exit; mov w0,#3; exit: ret
          0x97fffffeu, 0x35000040u, Success, 0xd65f03c0u,
          // caller: bl verify; mov w0,#0; ret
          0x97fffffcu, 0x52800000u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Caller;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Source,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    if (!Raw) {
      auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
      if (DeclaredVoid)
        Kernel->ScalarDefinitions.emplace_back(Verify,
                                               types::BTFScalarDefinition{});
      Image.AArch64LinuxKernel = std::move(Kernel);
    }
    if (Patched)
      Image.BytePatchRanges.emplace_back(Verify + 8, 4);
    return fasttest::decompile(
        Image, {{Source, "status"}, {Verify, "verify"}, {Caller, "caller"}});
  };
  constexpr uint32_t Constant = 0x52800060, Nop = 0xd503201f;
  const auto Text = Decode(Constant);
  expectHas(Text, "verify", {"uint32_t verify(", "status(", "return 3;"});
  for (const auto &Skip :
       {Decode(Nop), Decode(Constant, true), Decode(Constant, false, true),
        Decode(Constant, false, false, true)})
    expectHas(Skip, "verify", {"void verify("});
}

TEST(FastPrototype, KernelCheckedStatusIsNotAnObservedReturnInItsCaller) {
  constexpr va_t Source = 0x401000, Verify = Source + 8, Send = Verify + 16;
  uint8_t Code[32]{};
  size_t Offset = 0;
  for (uint32_t Word : {// status: ldr w0,[x19]; ret
                        0xb9400260u, 0xd65f03c0u,
                        // verify: bl status; cbnz w0,exit; mov w0,#3; exit: ret
                        0x97fffffeu, 0x35000040u, 0x52800060u, 0xd65f03c0u,
                        // send: mov w1,#7; b verify
                        0x528000e1u, 0x17fffffbu}) {
    writeLE<uint32_t>(Code + Offset, Word);
    Offset += 4;
  }
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Source;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Source,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  const auto Text = fasttest::decompile(
      Image, {{Source, "status"}, {Verify, "verify"}, {Send, "send"}});
  expectHas(Text, "verify", {"uint32_t verify(", "return 3;"});
  expectHas(Text, "send", {"void send(", "verify("});
}

TEST(FastPrototype, KernelCheckedAndDirectExitsShareOneProducer) {
  constexpr va_t Finish = 0x401000, Other = Finish + 8, Prepare = Other + 8,
                 Verify = Prepare + 8, Forward = Verify + 16;
  const auto Decode = [&](uint32_t First, uint32_t Last, bool Patched = false) {
    uint8_t Code[44]{};
    size_t Offset = 0;
    for (uint32_t Word :
         {// finish: ldr w0,[x19]; ret; other: ldr w0,[x20]; ret
          0xb9400260u, 0xd65f03c0u, 0xb9400280u, 0xd65f03c0u,
          // prepare: b finish; nop
          First, 0xd503201fu,
          // verify: bl prepare; cbnz w0,exit; b finish; exit: ret
          0x97fffffeu, 0x35000040u, Last, 0xd65f03c0u,
          // forward: b verify
          0x17fffffcu}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Finish;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Finish,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
    if (Patched)
      Image.BytePatchRanges.emplace_back(Verify, 4);
    return fasttest::decompile(Image, {{Finish, "finish"},
                                       {Other, "other"},
                                       {Prepare, "prepare"},
                                       {Verify, "verify"},
                                       {Forward, "forward"}});
  };
  constexpr uint32_t First = 0x17fffffc, Last = 0x17fffff8;
  const auto Text = Decode(First, Last);
  expectHas(Text, "verify", {"uint32_t verify(", "prepare(", "return finish("});
  for (const auto &Skip : {Decode(First + 2, Last), Decode(First, Last + 2),
                           Decode(First, Last, true)})
    expectHas(Skip, "verify", {"void verify("});
}

TEST(FastPrototype, KernelErrorNeedsACallerTestingTheReturnedWord) {
  constexpr va_t Entry = 0x401000, Reader = Entry + 20;
  const auto Decode = [&](uint32_t Test, uint32_t Error = 0x128002a0,
                          bool Kernel = true, bool Declared = false) {
    uint8_t Code[40]{};
    size_t Offset = 0;
    for (uint32_t Word :
         {// check: cbz w0,fail; mov w0,#1; ret; fail: mov w0,#-22; ret
          0x34000060u, 0x52800020u, 0xd65f03c0u, Error, 0xd65f03c0u,
          // use: bl check; tbnz w0,#31,bad; mov w0,#1; ret; bad: ret
          0x97fffffbu, Test, 0x52800020u, 0xd65f03c0u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Reader;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    if (Kernel) {
      auto Metadata = std::make_shared<AArch64LinuxKernelMetadata>();
      if (Declared) {
        types::BTFScalarDefinition D;
        D.Result = {4, false, false};
        D.Parameters = {{{4, false, false}, "selector"}};
        Metadata->ScalarDefinitions.emplace_back(Entry, std::move(D));
      }
      Image.AArch64LinuxKernel = std::move(Metadata);
    }
    return fasttest::decompile(Image, {{Entry, "check"}, {Reader, "use"}});
  };
  constexpr uint32_t Negative = 0x37f80060;
  const auto Text = Decode(Negative);
  EXPECT_TRUE(functionText(Text, "check").starts_with("int32_t check("))
      << Text;
  expectHas(Text, "check", {"return -22;", "return 1;"});
  expectHas(Decode(0x36f80060), "check", {"int32_t check(", "return -22;"});
  for (const auto &No :
       {Decode(0x37f00060), Decode(0x35000060), Decode(0xb7f80060),
        Decode(Negative, 0x12800000), Decode(Negative, 0x1281ffe0),
        Decode(Negative, 0x128002a0, false),
        Decode(Negative, 0x128002a0, true, true)})
    EXPECT_FALSE(functionText(No, "check").starts_with("int32_t check(")) << No;
}

TEST(FastPrototype, KernelStatusNeedsIndependentResultsAndFourBytes) {
  constexpr va_t Entry = 0x401000, Reader = Entry + 20;
  constexpr uint32_t Zero = 0x52800000, Invalid = 0x128002a0;
  const auto Decode = [&](uint32_t Success, uint32_t Error, bool Kernel = true,
                          bool Patched = false, bool Unsigned = false) {
    uint8_t Code[32]{};
    size_t Offset = 0;
    for (uint32_t Word :
         {// check: cbz w0,fail; mov w0,#0; ret; fail: mov w0,#-22; ret
          0x34000060u, Success, 0xd65f03c0u, Error, 0xd65f03c0u,
          // use: bl check; add w0,w0,#1; ret
          0x97fffffbu, 0x11000400u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Reader;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    if (Kernel) {
      auto Metadata = std::make_shared<AArch64LinuxKernelMetadata>();
      if (Unsigned) {
        types::BTFScalarDefinition D;
        D.Result = {4, false, false};
        D.Parameters = {{{4, false, false}, "selector"}};
        Metadata->ScalarDefinitions.emplace_back(Entry, std::move(D));
      }
      Image.AArch64LinuxKernel = std::move(Metadata);
    }
    if (Patched)
      Image.BytePatchRanges.emplace_back(Entry + 12, 4);
    return fasttest::decompile(Image, {{Entry, "check"}, {Reader, "use"}});
  };
  const auto Text = Decode(Zero, Invalid);
  EXPECT_TRUE(functionText(Text, "check").starts_with("int32_t check("))
      << Text;
  expectHas(Text, "check", {"return -22;", "return 0;"});
  expectHas(Text, "use", {"(uint32_t)check(", "+ 1;"});
  // Two distinct errors also suffice. Neither a repeated literal, the
  // all-ones sentinel nor a constant outside the error range does.
  const auto Pair = Decode(0x12800160, Invalid);
  EXPECT_TRUE(functionText(Pair, "check").starts_with("int32_t check("))
      << Pair;
  expectHas(Pair, "check", {"return -12;", "return -22;"});
  for (const auto &No : {Decode(Zero, 0x12800000), Decode(Zero, 0x1281ffe0),
                         Decode(Invalid, Invalid), Decode(Zero, Invalid, false),
                         Decode(Zero, Invalid, true, true),
                         Decode(Zero, Invalid, true, false, true)})
    expectHas(No, "check", {"uint32_t check("});
  // A full x0 error pointer is not an int even in the same shape.
  expectHas(Decode(Zero, 0x928002a0), "check", {"uint64_t check("});
}

TEST(FastPrototype, KernelConstantSelectorExcludesOnlyTheImpossibleExit) {
  constexpr va_t Entry = 0x401000, Wrapper = Entry + 8, Reader = Entry + 32;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "notify"}, {Wrapper, "dispatch"}, {Reader, "consume"}};
  const auto Decode = [&](uint32_t Set, uint32_t Test) {
    uint8_t Code[44]{};
    unsigned Offset = 0;
    for (uint32_t Word : {// notify leaves 7 in w0 but is declared void.
                          0x528000e0u, 0xd65f03c0u,
                          // dispatch: bl notify; set w8; test w8,other; ret
                          0x97fffffeu, Set, Test, 0xd65f03c0u,
                          // other: mov w0,#9; ret
                          0x52800120u, 0xd65f03c0u,
                          // consume: bl dispatch; add w0,w0,#1; ret
                          0x97fffffau, 0x11000400u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Reader;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->ScalarDefinitions.emplace_back(Entry, types::BTFScalarDefinition{});
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::decompile(Image, Functions);
  };
  constexpr uint32_t Zero = 0x52800008, One = 0x52800028;
  // Read a changing value into x8. Leaving x8 untouched would make it
  // an input in the AAPCS64 indirect result register.
  constexpr uint32_t ReadCounter = 0xd53be048; // mrs x8, cntvct_el0
  constexpr uint32_t IfZero = 0x34000048, IfNonzero = 0x35000048;
  for (auto Test : {IfZero, IfNonzero}) {
    SCOPED_TRACE(Test);
    const auto Definite = Decode(Test == IfZero ? Zero : One, Test);
    expectHas(Definite, "notify", {"void notify("});
    expectHas(Definite, "dispatch", {"notify();", "return 9;"});
    const auto Dispatch = fasttest::functionText(Definite, "dispatch");
    EXPECT_EQ(Dispatch.find("= notify("), std::string::npos) << Definite;
    EXPECT_EQ(Dispatch.find("return notify("), std::string::npos) << Definite;
    EXPECT_EQ(Dispatch.find("if ("), std::string::npos) << Definite;
    expectHas(Definite, "consume", {"dispatch(", "+ 1"});
    // The fallthrough returns what notify left. A possible path is enough.
    for (auto Set : {Test == IfZero ? One : Zero, ReadCounter}) {
      SCOPED_TRACE(Set);
      expectHas(Decode(Set, Test), "notify", {"return 7;"});
    }
  }
}

TEST(FastPrototype, UnknownKernelCallNeedsIndependentEmptyExits) {
  constexpr va_t Entry = 0x401000, Dispatch = Entry + 20, Notify = Entry + 56;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "invoke"}, {Dispatch, "dispatch"}, {Notify, "notify"}};
  constexpr uint32_t Ignore = 0x528000a0, Use = 0x11000400;
  constexpr uint32_t Bypass = 0x340000c0, Nop = 0xd503201f;
  const auto Fixture = [&](uint32_t After, uint32_t Branch, uint32_t Callee,
                           bool Void = true) {
    uint8_t Code[64]{};
    size_t Offset = 0;
    for (uint32_t W :
         {// invoke: save lr, call dispatch, use or replace x0, restore.
          0xa9bf7bfdu, 0x94000004u, After, 0xa8c17bfdu, 0xd65f03c0u,
          // dispatch: bypass both calls, call through x2 or call notify.
          0xa9bf7bfdu, Branch, 0x34000061u, 0xd63f0040u, 0x14000003u,
          0x94000004u, Nop, 0xa8c17bfdu, 0xd65f03c0u,
          // notify: return without a result or tail-call through x3.
          Callee, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, W);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    if (!Void)
      D.Result = {4, true, false};
    Kernel->ScalarDefinitions.emplace_back(Notify, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  const auto Image = Fixture(Ignore, Bypass, Nop);
  const auto Text = fasttest::decompile(Image, Functions);
  expectHas(Text, "dispatch", {"void dispatch(", "notify();"});
  const auto KeepsResult = [&](const BinaryImage &Input) {
    const auto Output = fasttest::decompile(Input, Functions);
    EXPECT_EQ(Output.find("void dispatch("), std::string::npos) << Output;
  };
  KeepsResult(Fixture(Use, Bypass, Nop));
  KeepsResult(Fixture(Ignore, Nop, Nop));
  KeepsResult(Fixture(Ignore, Bypass, 0xd61f0060));
  KeepsResult(Fixture(Ignore, Bypass, Nop, false));
  const auto Open =
      fasttest::decompile(Image, {{Dispatch, "dispatch"}, {Notify, "notify"}});
  EXPECT_EQ(Open.find("void dispatch("), std::string::npos) << Open;
}

TEST(FastPrototype, UnusedKernelArgumentKeepsAssignmentsOnEitherPath) {
  constexpr va_t Entry = 0x401000;
  constexpr uint32_t Nop = 0xd503201f, Set = 0x52800161; // mov w1, #11
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "dispatch"}, {Entry + 40, "prepare"}, {Entry + 52, "consume"}};
  const auto Decode = [&](uint32_t BeforeCall, uint32_t AfterCall,
                          uint32_t Store, uint32_t Clobber = 0) {
    const uint32_t Words[]{
        0xa9bf7bfd,
        0xb4000080, // save; cbz x0, join
        BeforeCall,
        0x94000007,
        AfterCall, // bl prepare; optionally set w1
        0xd2800200,
        0x94000007, // join: mov x0, #16; bl consume
        0x528000e0,
        0xa8c17bfd,
        0xd65f03c0, // mov w0, #7; restore; ret
        Clobber ? Clobber : Nop,
        Clobber ? 0x91000421u : // add x1, x1, #1
            BeforeCall == Set ? 0xf9000001u
                              : 0x52800001u, // str x1, [x0] or mov w1, #0
        0xd65f03c0,
        Store,
        0xd65f03c0, // consume: str ...; ret
    };
    uint8_t Code[sizeof(Words)];
    for (size_t I = 0; I < std::size(Words); ++I)
      writeLE<uint32_t>(Code + I * 4, Words[I]);
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Parameters.push_back({{8, false, true}, "ptr"});
    D.Result = {4, false, false};
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    D.Result = {};
    D.Parameters.push_back({{8, false, false}, "value"});
    auto Prepare = D;
    if (BeforeCall == Nop)
      Prepare.Parameters.pop_back();
    Kernel->ScalarDefinitions.emplace_back(Entry + 40, std::move(Prepare));
    Kernel->ScalarDefinitions.emplace_back(Entry + 52, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::decompile(Image, Functions);
  };
  constexpr uint32_t Clear = 0xf900001f; // str xzr, [x0]
  constexpr uint32_t Save = 0xf9000001;  // str x1, [x0]
  // One path passes a value clobbered by prepare. The other forwards
  // an argument that dispatch never received.
  // An explicit setup before an unconditional overwrite cannot
  // supply the next call either.
  for (const auto &Unused :
       {Decode(Nop, Nop, Clear), Decode(Set, Nop, Clear, Nop)}) {
    expectHas(Unused, "dispatch",
              {"uint32_t dispatch(void *x0 /* ptr */)",
               "consume(0x10, /* unused */ x1);", "return 7;"});
    EXPECT_EQ(Unused.find("__second_result"), std::string::npos) << Unused;
  }
  constexpr uint32_t Skip = 0xb4000040; // cbz x0, ret
  // A real assignment on the taken path (including one preserved
  // across prepare), or a read by consume, must keep the operand.
  for (const auto &Live :
       {Decode(Nop, Set, Clear), Decode(Set, Nop, Clear),
        Decode(Set, Nop, Clear, Skip), Decode(Nop, Nop, Save)}) {
    expectHas(Live, "dispatch", {"consume(0x10, x1);"});
    EXPECT_EQ(Live.find("/* unused */"), std::string::npos) << Live;
  }
}

TEST(FastPrototype, UnusedKernelSecondArgumentDoesNotReadThePreviousResult) {
  constexpr va_t Entry = 0x401000;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "caller"},
      {Entry + 32, "bridge"},
      {Entry + 48, "notify"},
      {Entry + 60, "consume"},
      {Entry + 72, "forward"}};
  constexpr uint32_t Nop = 0xd503201f, Five = 0x528000a0, Ret = 0xd65f03c0;
  const auto Fixture = [&](uint32_t First, uint32_t Second, uint32_t Use,
                           uint32_t Exit, bool Declared,
                           uint32_t Start = 0x0b020000u) {
    uint8_t Code[80]{};
    size_t Offset = 0;
    for (uint32_t W :
         {// caller: save; bl bridge; ...; mov w2, #3; ...; bl consume
          0xa9bf7bfdu, 0x94000007u, First, 0x52800062u, Second, 0x9400000au,
          0xa8c17bfdu, Ret,
          // bridge: save; bl notify; restore; ret
          0xa9bf7bfdu, 0x94000003u, 0xa8c17bfdu, Ret,
          // notify: mov w1, #9; mov w0, #7; ret
          0x52800121u, 0x528000e0u, Ret,
          // consume: add w0, w0, w2; ...; ret or tail call
          Start, Use, Exit,
          // forward: add w0, w0, w1; ret
          0x0b010000u, Ret}) {
      writeLE<uint32_t>(Code + Offset, W);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->ScalarDefinitions.emplace_back(Entry + 48,
                                           types::BTFScalarDefinition{});
    if (Declared) {
      types::BTFScalarDefinition D;
      D.Result = {4, false, false};
      for (const char *Name : {"a", "middle", "b"})
        D.Parameters.push_back({{4, false, false}, Name});
      Kernel->ScalarDefinitions.emplace_back(Entry + 60, std::move(D));
    }
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };

  // The middle register is counted to reach w2. It was last clobbered
  // by a void call. Nothing in consume observes that register.
  for (bool Declared : {false, true}) {
    auto Image = Fixture(Five, Nop, Nop, Ret, Declared);
    const auto Ignored = fasttest::decompile(Image, Functions);
    expectHas(Ignored, "notify", {"void notify()"});
    expectHas(Ignored, "bridge", {"void bridge()", "notify();"});
    expectHas(Ignored, "caller",
              {"bridge();", "consume(5, /* unused */ x1, 3)"});
    EXPECT_EQ(Ignored.find("__second_result"), std::string::npos) << Ignored;

    // An explicit argument and a real result use survive independently.
    const auto Set = fasttest::decompile(
        Fixture(Five, 0x52800161u, Nop, Ret, Declared), Functions);
    expectHas(Set, "caller", {"consume(5, 0xb, 3)"});
    EXPECT_EQ(Set.find("/* unused */"), std::string::npos) << Set;
    const auto Used = fasttest::decompile(
        Fixture(0x11000400u, Nop, Nop, Ret, Declared), Functions);
    expectHas(Used, "notify", {"return 7;"});
    expectHas(Used, "bridge", {"return notify();"});
    expectHas(Used, "caller", {"bridge()", "+ 1"});

    // A read of w1 or a transfer leaving it live is not an argument gap.
    for (const auto &Reads : {Fixture(Five, Nop, 0x0b010000u, Ret, Declared),
                              Fixture(Five, Nop, Nop, 0x14000001u, Declared)}) {
      const auto Printed = fasttest::decompile(Reads, Functions);
      EXPECT_EQ(Printed.find("/* unused */"), std::string::npos) << Printed;
      expectHas(Printed, "caller", {"__second_result()"});
    }
    if (Declared) {
      // cbz w0, done; bl consume; done: ret. Only the recursive
      // declaration asks for w1. Change the test to w1 to observe it.
      const auto Recursive = [&](uint32_t Condition) {
        return fasttest::decompile(
            Fixture(Five, Nop, 0x97ffffffu, Ret, true, Condition), Functions);
      };
      const auto Unobserved = Recursive(0x34000040u);
      expectHas(Unobserved, "caller", {"bridge();", "/* unused */"});
      EXPECT_EQ(Unobserved.find("__second_result"), std::string::npos)
          << Unobserved;
      // A path to a different function that reads x1 keeps it live.
      const auto Forward = Recursive(0x34000060u);
      expectHas(Forward, "caller", {"__second_result()"});
      const auto Explicit = fasttest::decompile(
          Fixture(Five, 0x52800161u, 0x97ffffffu, Ret, true, 0x34000040u),
          Functions);
      expectHas(Explicit, "caller", {"consume(5, 0xb, 3)"});
      auto Patched = Fixture(Five, Nop, 0x97ffffffu, Ret, true, 0x34000040u);
      Patched.BytePatchRanges.emplace_back(Entry + 60, 4);
      const auto EditedBody = fasttest::decompile(Patched, Functions);
      EXPECT_EQ(EditedBody.find("/* unused */"), std::string::npos)
          << EditedBody;
      const auto Observed = Recursive(0x34000041u);
      expectHas(Observed, "caller", {"__second_result()"});
      EXPECT_EQ(Observed.find("/* unused */"), std::string::npos) << Observed;
    }
    Image.BytePatchRanges.emplace_back(Entry + 60, 4);
    const auto Edited = fasttest::decompile(Image, Functions);
    EXPECT_EQ(Edited.find("/* unused */"), std::string::npos) << Edited;
  }
}

TEST(FastPrototype, KernelCallbackGapDoesNotChangeATypedEntry) {
  constexpr va_t Entry = 0x401000, Receiver = Entry + 24, Stub = Entry + 48;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "invoke"}, {Receiver, "callback"}, {Stub, "invoke_slot"}};
  constexpr uint32_t Nop = 0xd503201f, Read = 0x8b020000;
  const auto Render = [&](uint32_t CallerOp, uint32_t CalleeOp, bool Linked,
                          bool Patch = false, uint32_t Next = 0xd63f0000u) {
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    std::vector<uint8_t> Code;
    for (uint32_t Word : {
             // invoke: save; ...; mov w3, #9; bl callback; restore; ret
             0xa9bf7bfdu,
             CallerOp,
             0x52800123u,
             0x94000003u,
             0xa8c17bfdu,
             0xd65f03c0u,
             // callback: save; ...; add x1, x1, x3; blr x0; restore; ret
             0xa9bf7bfdu,
             CalleeOp,
             0x8b030021u,
             Next,
             0xa8c17bfdu,
             0xd65f03c0u,
             0x17fffff4u, // invoke_slot: b invoke
         }) {
      Code.resize(Code.size() + 4);
      writeLE<uint32_t>(&Code[Code.size() - 4], Word);
    }
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {4, true, false};
    D.Parameters = {{{8, false, false}, "one"}, {{8, false, false}, "two"}};
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    D.Parameters.push_back({{8, false, false}, "gap"});
    D.Parameters.push_back({{8, false, false}, "flag"});
    Kernel->ScalarDefinitions.emplace_back(Receiver, std::move(D));
    if (Linked)
      Kernel->ScalarForwarders.emplace_back(Stub, Entry);
    Image.AArch64LinuxKernel = std::move(Kernel);
    if (Patch)
      Image.BytePatchRanges.emplace_back(Receiver, 4);
    return fasttest::decompile(Image, Functions);
  };
  const auto Whole = Render(Nop, Nop, true);
  expectHas(Whole, "invoke", {"int32_t invoke(", "/* two */)", "callback("});
  expectHas(Whole, "invoke", {"/* unspecified */"});
  EXPECT_EQ(Whole.find("/* unused */"), std::string::npos) << Whole;
  for (auto Text :
       {Render(Nop, Read, true), Render(Read, Nop, true),
        Render(Nop, Nop, true, true),
        Render(Nop, Nop, true, false, 0xd61f0000u), Render(Nop, Nop, false)})
    EXPECT_EQ(functionText(Text, "invoke").find("/* two */)"),
              std::string::npos)
        << Text;
  // An explicit argument must survive even when no known reader needs it.
  const auto Set = Render(0x52800222u, Nop, true);
  expectHas(Set, "invoke", {"/* two */)", "0x11"});
  EXPECT_EQ(Set.find("/* unspecified */"), std::string::npos) << Set;
}

TEST(FastPrototype, LocalKernelWrapperOnlyForwardsAVoidCall) {
  constexpr va_t Entry = 0x401000, Wrapper = Entry + 8, Used = Entry + 24;
  const uint8_t Code[]{
      // notify: mov w0, #7; ret
      0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
      // wrapper: stp x29,x30,[sp,#-16]!; bl notify; ldp x29,x30,[sp],#16; ret
      0xfd, 0x7b, 0xbf, 0xa9, 0xfd, 0xff, 0xff, 0x97, 0xfd, 0x7b, 0xc1, 0xa8,
      0xc0, 0x03, 0x5f, 0xd6,
      // used: bl notify; add w0,w0,#1; ret
      0xfa, 0xff, 0xff, 0x97, 0x00, 0x04, 0x00, 0x11, 0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->ScalarDefinitions.emplace_back(Entry, types::BTFScalarDefinition{});
  Image.AArch64LinuxKernel = Kernel;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "notify"}, {Wrapper, "wrapper"}, {Used, "used"}};
  const auto Check = [&](va_t At, bool IsVoid,
                         const StatedFunctions *User = nullptr) {
    fast::FastDecompileOutput Direct, Local;
    auto Failure = fast::fastDecompileFunction(Image, Functions, At, Direct,
                                               nullptr, nullptr, User);
    ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
    const fast::FastViewReader Reader(Image, Functions, User);
    Failure = Reader.readLocal(At, Local);
    ASSERT_FALSE(bool(Failure)) << llvm::toString(std::move(Failure));
    ASSERT_EQ(Direct.Functions.size(), 1u);
    ASSERT_EQ(Local.Functions.size(), 1u);
    const auto &Text = Direct.Functions.front().Text;
    EXPECT_EQ(Text, Local.Functions.front().Text);
    EXPECT_NE(Text.find("notify("), std::string::npos) << Text;
    EXPECT_EQ(Text.find("return ") == std::string::npos, IsVoid) << Text;
    if (IsVoid)
      expectHas(Text, "wrapper", {"void wrapper(", "notify();"});
  };
  Check(Wrapper, true);
  Check(Used, false);
  StatedFunctions User;
  StatedFunction Override;
  Override.Returns = Result::Integer;
  Override.ResultBytes = 4;
  User.add(Wrapper, Override);
  Check(Wrapper, false, &User);
  Image.BytePatchRanges.emplace_back(Entry, 4);
  Check(Wrapper, false);
  Image.BytePatchRanges.clear();
  Kernel->ScalarDefinitions.front().second.Result = {4, true, false};
  Check(Wrapper, false);
  Kernel->ScalarDefinitions.clear();
  Check(Wrapper, false);
}

TEST(FastPrototype, KernelVoidExitOfAWrapperDoesNotReadAResult) {
  constexpr va_t Entry = 0x401000;
  const uint8_t Code[]{
      // notify: mov w0, #7; ret
      0xe0, 0x00, 0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6,
      // wrapper: cbz w0, other; b notify; other: mov w0, #7; ret
      0x40, 0x00, 0x00, 0x34, 0xfd, 0xff, 0xff, 0x17, 0xe0, 0x00, 0x80, 0x52,
      0xc0, 0x03, 0x5f, 0xd6,
      // ignore: mov w0, #5; bl wrapper; mov w0, #17; ret
      0xa0, 0x00, 0x80, 0x52, 0xfb, 0xff, 0xff, 0x97, 0x20, 0x02, 0x80, 0x52,
      0xc0, 0x03, 0x5f, 0xd6,
      // use: mov w0, #5; bl wrapper; add w0, w0, #1; ret
      0xa0, 0x00, 0x80, 0x52, 0xf7, 0xff, 0xff, 0x97, 0x00, 0x04, 0x00, 0x11,
      0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry + 24;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->ScalarDefinitions.emplace_back(Entry, types::BTFScalarDefinition{});
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Ignored = fasttest::decompile(
      Image,
      {{Entry, "notify"}, {Entry + 8, "wrapper"}, {Entry + 24, "ignore"}});
  expectHas(Ignored, "notify", {"void notify()"});
  expectHas(Ignored, "wrapper", {"void wrapper(", "notify();"});

  // A caller outside the selected set may hold the address. An
  // independently declared void exit still leaves no result on that path.
  const auto Open =
      fasttest::decompile(Image, {{Entry, "notify"}, {Entry + 8, "wrapper"}});
  expectHas(Open, "wrapper", {"void wrapper(", "notify();"});

  Image.Entry = Entry + 40;
  const auto Used = fasttest::decompile(
      Image, {{Entry, "notify"}, {Entry + 8, "wrapper"}, {Entry + 40, "use"}});
  expectHas(Used, "wrapper", {"return notify();"});
  expectHas(Used, "notify", {"return 7;"});
}

TEST(FastPrototype, PrivateVoidHintRequiresAnUnreadKernelExit) {
  constexpr va_t Entry = 0x401000, Wrapper = Entry + 8;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "notify"}, {Wrapper, "dispatch"}};
  const auto Fixture = [&](bool HasHint, unsigned Count, bool VoidTarget) {
    uint8_t Code[56]{};
    size_t Offset = 0;
    for (uint32_t W :
         {// notify: mov w0, #7; ret
          0x528000e0u, 0xd65f03c0u,
          // dispatch: paciasp; stp x29,x30,[sp,#-16]!; cbz x0, direct
          0xd503233fu, 0xa9bf7bfdu, 0xb4000060u,
          // blr x0; b done; direct: bl notify
          0xd63f0000u, 0x14000002u, 0x97fffff9u,
          // done: ldp x29,x30,[sp],#16; autiasp; ret
          0xa8c17bfdu, 0xd50323bfu, 0xd65f03c0u,
          // consume: bl dispatch; add w0,w0,#1; ret
          0x97fffff7u, 0x11000400u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, W);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry + 44;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    if (!VoidTarget)
      D.Result.Bytes = 4;
    Kernel->ScalarDefinitions.emplace_back(Entry, std::move(D));
    if (HasHint)
      Kernel->LocalVoidCandidates.emplace_back(Wrapper, Count);
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  auto Image = Fixture(true, 1, true);
  const auto Text = fasttest::decompile(Image, Functions);
  expectHas(Text, "dispatch", {"void dispatch(", "notify();"});
  const auto KeepsResult = [](const std::string &Output) {
    EXPECT_EQ(Output.find("void dispatch("), std::string::npos) << Output;
  };
  // Neither an indirect call nor a static spelling is enough by itself.
  KeepsResult(fasttest::decompile(Fixture(false, 1, true), Functions));
  KeepsResult(fasttest::decompile(Fixture(true, 0, true), Functions));
  KeepsResult(fasttest::decompile(Fixture(true, 1, false), Functions));
  auto Caller = Functions;
  Caller.emplace_back(Entry + 44, "consume");
  KeepsResult(fasttest::decompile(Image, Caller));
  StatedFunctions User;
  StatedFunction Signature;
  Signature.Returns = Result::Nothing;
  User.add(Entry, std::move(Signature));
  std::string Declared;
  llvm::raw_string_ostream OS(Declared);
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompile(Image, Functions, OS, nullptr, nullptr, &User)));
  KeepsResult(Declared);
  Image.BytePatchRanges.emplace_back(Wrapper, 4);
  KeepsResult(fasttest::decompile(Image, Functions));
}

TEST(FastPrototype, DiscardedMixedKernelExitsPreserveBothCallees) {
  constexpr va_t Entry = 0x501000, Local = Entry + 20, Clear = Local + 12,
                 Status = Clear + 8;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "start_work"},
      {Local, "try_work"},
      {Clear, "reset_device"},
      {Status, "read_status"}};
  constexpr uint32_t Ignore = 0x2a1f03e0, Use = 0x11000400;
  const auto Fixture = [&](bool Private, uint32_t After, bool FirstVoid,
                           bool TypedStatus) {
    uint8_t Code[48]{};
    size_t Offset = 0;
    for (uint32_t Word :
         {// start_work: save lr, call try_work, consume or ignore x0.
          0xa9bf7bfdu, 0x94000004u, After, 0xa8c17bfdu, 0xd65f03c0u,
          // try_work: cbz w0, +8; b reset_device; b read_status
          0x34000040u, 0x14000002u, 0x14000003u,
          // Each callee leaves a different constant in w0.
          0x528000e0u, 0xd65f03c0u, 0x52800060u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->EmbeddedTextStarts = {Entry, Local, Clear, Status};
    Kernel->LocalTextStarts = {false, Private, false, false};
    types::BTFScalarDefinition D;
    D.Result = {4, true, false};
    D.Parameters.push_back({{4, true, false}, "flag"});
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    Kernel->ScalarDefinitions.emplace_back(Local, D);
    D.Parameters.clear();
    Kernel->ScalarDefinitions.emplace_back(
        Clear, FirstVoid ? types::BTFScalarDefinition{} : D);
    if (TypedStatus)
      Kernel->ScalarDefinitions.emplace_back(Status, D);
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  const auto Image = Fixture(true, Ignore, true, true);
  const auto Text = fasttest::decompile(Image, Functions);
  expectHas(Text, "try_work",
            {"int32_t try_work(", "Declared result", "reset_device()",
             "read_status()"});
  expectHas(Text, "reset_device", {"void reset_device()"});
  expectHas(Text, "read_status", {"int32_t read_status()", "return 3;"});
  const auto Body = fasttest::functionText(Text, "try_work");
  EXPECT_EQ(Body.find("return reset_device("), std::string::npos) << Text;
  for (const auto &Reject :
       {Fixture(false, Ignore, true, true), Fixture(true, Use, true, true),
        Fixture(true, Ignore, false, true),
        Fixture(true, Ignore, true, false)}) {
    const auto Keep = fasttest::decompile(Reject, Functions);
    EXPECT_EQ(Keep.find("Declared result"), std::string::npos) << Keep;
  }
  StatedFunctions Overrides;
  Overrides.add(Status, prototype(Result::Integer, 4, {}));
  std::string Output;
  llvm::raw_string_ostream OS(Output);
  if (auto Err = fast::fastDecompile(Image, Functions, OS, nullptr, nullptr,
                                     &Overrides))
    FAIL() << llvm::toString(std::move(Err));
  EXPECT_EQ(Output.find("Declared result"), std::string::npos) << Output;
}

TEST(FastPrototype, X64OverwrittenBranchKeepsShortCircuitCalls) {
  // The join overwrites EAX on both paths. The first check must still
  // run exactly once, and the second only if the first was nonzero.
  constexpr va_t Entry = 0x401000;
  for (bool Joined : {false, true}) {
    for (bool Indirect : {false, true}) {
      uint8_t Code[] = {0xe8, 0x1b, 0,    0,    0, // call first_check
                        0x85, 0xc0, 0x74, 14,      // test eax, eax / je done
                        0xe8, 0x1a, 0,    0,    0, // call second_check
                        0x85, 0xc0, 0x74, 5,       // test eax, eax / je done
                        0xb8, 7,    0,    0,    0, // mov eax, 7
                        0x31, 0xc0, 0xc3,          // done: xor eax, eax / ret
                        0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xb8,
                        1,    0,    0,    0,    0xc3, 0x90, 0x90, // first_check
                        0xb8, 2,    0,    0,    0,    0xc3}; // second_check
      if (!Joined)
        std::fill(Code + 9, Code + 18, 0x90);
      if (Indirect) {
        // call qword ptr [rdi + 24]
        constexpr uint8_t ViaSlot[] = {0xff, 0x57, 0x18, 0x90, 0x90};
        std::copy(std::begin(ViaSlot), std::end(ViaSlot), Code);
      }
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Bits = Bitness::Bits64;
      Image.Format = BinaryFormat::ELF;
      Image.Base = Image.Entry = Entry;
      fasttest::mapBytes(Image, ".text", Entry,
                         SegmentFlags::Readable | SegmentFlags::Executable,
                         std::begin(Code), std::end(Code));
      const auto Body = functionText(
          fasttest::decompile(Image, {{Entry, "run_checks"},
                                      {Entry + 32, "first_check"},
                                      {Entry + 40, "second_check"}}),
          "run_checks");
      SCOPED_TRACE(Body);
      const llvm::StringRef Text(Body);
      const llvm::StringRef First = Indirect ? ")()" : "first_check(";
      EXPECT_EQ(Text.count(First), 1u);
      EXPECT_EQ(Text.count("second_check("), Joined ? 1u : 0u);
      if (Joined) {
        const size_t Test =
            std::min(Text.find("== 0 || "), Text.find("!= 0 && "));
        EXPECT_LT(Text.find(First), Test);
        EXPECT_LT(Test, Text.find("second_check("));
      }
      EXPECT_TRUE(Text.contains("return 0;"));
    }
  }
}

TEST(FastPrototype, DiscardedBranchKeepsEachCallInItsCondition) {
  constexpr va_t Entry = 0x500000, First = Entry + 32, Second = First + 8;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "run_checks"}, {First, "first_check"}, {Second, "second_check"}};
  const auto Read = [&](bool Joined, bool UsesResult) {
    uint8_t Code[48]{};
    size_t At = 0;
    for (uint32_t W :
         {// stp fp, lr, [sp, #-16]!; bl first_check
          0xa9bf7bfdu, 0x94000007u,
          // With two tests, skip the second call when the first fails.
          Joined ? 0x34000080u : 0xd503201fu,
          Joined ? 0x94000007u : 0xd503201fu,
          // cbz w0, out; mov w0, #7; out: ldp fp, lr, [sp], #16; ret
          0x34000040u, 0x528000e0u, 0xa8c17bfdu, 0xd65f03c0u,
          // Both checks return an integer.
          0x52800020u, 0xd65f03c0u, 0x52800040u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + At, W);
      At += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {4, true, false};
    Kernel->ScalarDefinitions.emplace_back(
        Entry, UsesResult ? D : types::BTFScalarDefinition{});
    Kernel->ScalarDefinitions.emplace_back(First, D);
    Kernel->ScalarDefinitions.emplace_back(Second, D);
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::functionText(fasttest::decompile(Image, Functions),
                                  "run_checks");
  };
  for (bool Joined : {false, true}) {
    for (bool UsesResult : {false, true}) {
      const std::string Body = Read(Joined, UsesResult);
      SCOPED_TRACE(Body);
      const llvm::StringRef Text(Body);
      EXPECT_EQ(Text.count("first_check("), 1u);
      EXPECT_EQ(Text.count("second_check("), Joined ? 1u : 0u);
      if (UsesResult)
        EXPECT_TRUE(Text.contains("return "));
      else {
        EXPECT_TRUE(Text.contains("void run_checks("));
        if (Joined)
          EXPECT_TRUE(Text.contains(" && ") || Text.contains(" || "));
      }
    }
  }
}

TEST(FastPrototype, AReadAfterACallRespectsTheRenderedVoidReturn) {
  constexpr va_t Entry = 0x401000, Target = Entry + 24;
  const auto render = [&](bool GivesResult) {
    // Both callers use w0 after the call. On one arm the callee stops
    // at a trap. Only its other arm reaches the return instruction.
    uint8_t Code[48]{};
    unsigned Off = 0;
    for (uint32_t W :
         {0xd503245fu, 0xa9bf7bfdu, 0x94000004u, 0x11000400u, 0xa8c17bfdu,
          0xd65f03c0u, // bti c; save; bl; add w0, w0, #1; restore; ret
          0xd503245fu, 0xb4000061u, 0xd4000001u, 0xd4210000u,
          GivesResult ? 0x528000e0u : 0xd503201fu, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Off, W);
      Off += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::Raw;
    Image.Entry = Entry;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    Image.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
    return fasttest::decompile(Image, {{Entry, "caller"}, {Target, "step"}});
  };
  const auto Empty = render(false);
  expectHas(Empty, "step", {"void step("});
  expectHas(Empty, "caller", {"(step(x0, x1), __left_by_call(x0))", "+ 1;"});
  const auto Value = render(true);
  expectHas(Value, "step", {"return 7;"});
  expectHas(Value, "caller", {"step(", "+ 1;"});
  EXPECT_EQ(Value.find("__left_by_call("), std::string::npos) << Value;
}

TEST(FastPrototype, DiscardedKernelResultKeepsItsDeclarationAndVoidCalls) {
  constexpr va_t Entry = 0x401000, Local = Entry + 20, Sink = Local + 20;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "start_work"}, {Local, "try_work"}, {Sink, "reset_device"}};
  constexpr uint32_t Clear = 0x2a1f03e0, Consume = 0x11000400;
  const auto Fixture = [&](bool Private, uint32_t After, bool Void,
                           uint32_t Last = 0xd503201fu) {
    uint8_t Code[48]{};
    size_t Offset = 0;
    for (uint32_t W :
         {// start_work: save lr; bl try_work; ...; restore; ret
          0xa9bf7bfdu, 0x94000004u, After, 0xa8c17bfdu, 0xd65f03c0u,
          // try_work: save lr; bl reset_device; ...; restore; ret
          0xa9bf7bfdu, 0x94000004u, Last, 0xa8c17bfdu, 0xd65f03c0u,
          // reset_device: mov w0, #7; ret
          0x528000e0u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, W);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    Kernel->EmbeddedTextStarts = {Entry, Local, Sink};
    Kernel->LocalTextStarts = {false, Private, false};
    types::BTFScalarDefinition D;
    D.Result = {4, true, false};
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    Kernel->ScalarDefinitions.emplace_back(Local, D);
    if (Void)
      D.Result = {};
    Kernel->ScalarDefinitions.emplace_back(Sink, D);
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  const auto Image = Fixture(true, Clear, true);
  const auto Text = fasttest::decompile(Image, Functions);
  expectHas(Text, "try_work",
            {"int32_t try_work()", "Declared result", "reset_device();"});
  expectHas(Text, "reset_device", {"void reset_device()"});
  const auto Body = fasttest::functionText(Text, "try_work");
  EXPECT_EQ(Body.find("= reset_device("), std::string::npos) << Text;
  EXPECT_EQ(Body.find("return reset_device("), std::string::npos) << Text;
  auto Patched = Fixture(true, Clear, true);
  Patched.BytePatchRanges.emplace_back(Local, 4);
  for (const auto &Reject :
       {Fixture(false, Clear, true), Fixture(true, Consume, true),
        Fixture(true, 0xd503201fu, true), Fixture(true, Clear, true, Clear),
        Fixture(true, Clear, false), Patched}) {
    const auto Keep = fasttest::decompile(Reject, Functions);
    EXPECT_EQ(Keep.find("Declared result"), std::string::npos) << Keep;
    EXPECT_NE(Keep.find("reset_device("), std::string::npos) << Keep;
  }
  // A matching declaration supplied by the analyst carries no evidence
  // about how this particular image was optimized.
  for (va_t Overridden : {Local, Sink}) {
    StatedFunctions Overrides;
    Overrides.add(Overridden, Overridden == Local
                                  ? prototype(Result::Integer, 4, {})
                                  : prototype(Result::Nothing, 0, {}));
    std::string Output;
    llvm::raw_string_ostream OS(Output);
    if (auto Err = fast::fastDecompile(Image, Functions, OS, nullptr, nullptr,
                                       &Overrides))
      FAIL() << llvm::toString(std::move(Err));
    EXPECT_EQ(Output.find("Declared result"), std::string::npos) << Output;
  }
  // The immediate caller can pass x0 on untouched to its own caller.
  // A later read must still withdraw the provisional inference.
  auto Chain = Fixture(true, 0xd503201fu, true);
  constexpr va_t Parent = Entry - 20;
  uint8_t Caller[20]{};
  size_t Off = 0;
  for (uint32_t Word :
       {0xa9bf7bfdu, 0x94000004u, Consume, 0xa8c17bfdu, 0xd65f03c0u}) {
    writeLE<uint32_t>(Caller + Off, Word);
    Off += 4;
  }
  fasttest::mapBytes(Chain, ".parent", Parent,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Caller), std::end(Caller));
  Chain.Entry = Parent;
  auto All = Functions;
  All.insert(All.begin(), {Parent, "parent"});
  const auto Forwarded = fasttest::decompile(Chain, All);
  EXPECT_EQ(Forwarded.find("Declared result"), std::string::npos) << Forwarded;
  expectHas(Forwarded, "try_work", {"return", "reset_device("});
}

TEST(FastPrototype, VoidCallbackWithUnusedContextKeepsItsOwnPrototype) {
  constexpr va_t Entry = 0x401000, Callback = Entry + 28;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "caller"}, {Callback, "update"}, {Entry + 56, "reset"}};
  const auto Fixture = [&](bool Proven, uint32_t Before, uint32_t After,
                           uint32_t Test = 0xb4000049u) {
    uint8_t Code[68]{};
    size_t Offset = 0;
    for (uint32_t W : {// caller: bti c; stp x29,x30,[sp,#-16]!; ...; bl update
                       0xd503245fu, 0xa9bf7bfdu, Before, 0x94000004u, After,
                       0xa8c17bfdu, 0xd65f03c0u,
                       // update: mrs x9, TPIDR_EL1; cbz x9, return; bl reset
                       0xd503245fu, 0xa9bf7bfdu, 0xd538d089u, Test, 0x94000003u,
                       0xa8c17bfdu, 0xd65f03c0u,
                       // reset: bti c; mov x0, #2; ret
                       0xd503245fu, 0xd2800040u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, W);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {4, true, false};
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    D.Result = {};
    D.Parameters.push_back({{8, false, true}, "discard"});
    Kernel->ScalarDefinitions.emplace_back(Callback, D);
    if (Proven)
      Kernel->UnusedArgumentRegisters.try_emplace(Callback, 1);
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  constexpr uint32_t Nop = 0xd503201f, Clear = 0x2a1f03e0;
  auto Image = Fixture(true, Nop, Clear);
  const auto All = fasttest::decompile(Image, Functions);
  expectHas(All, "caller", {"int32_t caller()", "update(/* unused */ x0);"});
  expectHas(All, "update", {"void update(void *x0 /* discard */)"});
  const auto One = [&](const BinaryImage &Img) {
    fast::FastDecompileOutput Output;
    if (auto Err = fast::fastDecompileFunction(Img, Functions, Entry, Output)) {
      ADD_FAILURE() << llvm::toString(std::move(Err));
      return std::string{};
    }
    return Output.Functions.front().Text;
  };
  EXPECT_NE(One(Image).find("update(/* unused */ x0);"), std::string::npos)
      << One(Image);
  for (const auto &Reject :
       {Fixture(false, Nop, Clear), Fixture(true, 0xd2800040, Clear),
        Fixture(true, Nop, 0x11000400)}) {
    const auto Text = One(Reject);
    EXPECT_EQ(Text.find("/* unused */"), std::string::npos) << Text;
  }
  // An observed read (cbz x0) in a whole-image analysis wins even
  // if an inconsistent image supplies the same unused-context bit.
  const auto Reads =
      fasttest::decompile(Fixture(true, Nop, Clear, 0xb4000040u), Functions);
  EXPECT_EQ(Reads.find("/* unused */"), std::string::npos) << Reads;
  Image.BytePatchRanges.emplace_back(Callback, 4);
  EXPECT_EQ(One(Image).find("/* unused */"), std::string::npos);
}

TEST(FastPrototype, KernelLeafCanLeaveADeclaredArgumentUnused) {
  constexpr va_t Entry = 0x401000;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "leaf"}, {Entry + 8, "query"}};
  const auto Fixture = [&](uint32_t Store, uint32_t BeforeCall) {
    // The caller may omit a value that the entire leaf ignores, even
    // though its formal parameter remains in the kernel's declaration.
    const uint32_t Words[]{
        Store,      0xd65f03c0, // leaf: str ...; ret
        BeforeCall, 0x97fffffd,
        0x528000e0, 0xd65f03c0, // ...; bl leaf; mov w0, #7; ret
    };
    std::vector<uint8_t> Code;
    for (uint32_t Word : Words)
      for (unsigned Shift = 0; Shift < 32; Shift += 8)
        Code.push_back(static_cast<uint8_t>(Word >> Shift));
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry + 8;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Parameters = {{{8, false, true}, "ptr"}, {{8, false, true}, "name"}};
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    D.Parameters.pop_back();
    D.Result = {4, false, false};
    Kernel->ScalarDefinitions.emplace_back(Entry + 8, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return Image;
  };
  const auto Decode = [&](uint32_t Store, uint32_t BeforeCall) {
    return fasttest::decompile(Fixture(Store, BeforeCall), Functions);
  };
  constexpr uint32_t Clear = 0xf900001f; // str xzr, [x0]
  constexpr uint32_t Save = 0xf9000001;  // str x1, [x0]
  constexpr uint32_t Nop = 0xd503201f;
  const auto Ignored = Decode(Clear, Nop);
  expectHas(Ignored, "query",
            {"uint32_t query(void *x0 /* ptr */)", "leaf(x0, /* unused */ x1);",
             "return 7;"});
  expectHas(Ignored, "leaf",
            {"void leaf(void *x0 /* ptr */, void *x1 /* name */)"});

  // An unrelated function loops forever. Discovering that fact changes
  // no caller, but the same argument check must still run on query.
  auto More = Functions;
  More.emplace_back(Entry + 0x1000, "spin");
  const uint8_t Loop[] = {0, 0, 0, 0x14}; // b .
  for (uint32_t Store : {Clear, Save}) {
    auto WithLoop = Fixture(Store, Nop);
    fasttest::mapBytes(WithLoop, ".text.spin", Entry + 0x1000,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Loop), std::end(Loop));
    const auto Listing = fasttest::decompile(WithLoop, More);
    EXPECT_EQ(fasttest::functionText(Listing, "query"),
              fasttest::functionText(Decode(Store, Nop), "query"))
        << Listing;
  }

  // The single-body API has no evidence that leaf leaves x1 alone. An
  // exact page that did read leaf must agree with the whole listing.
  auto Image = Fixture(Clear, Nop);
  fast::FastDecompileOutput One;
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompileFunction(Image, Functions, Entry + 8, One)));
  ASSERT_EQ(One.Functions.size(), 1u);
  EXPECT_EQ(One.Functions[0].Text.find("/* unused */"), std::string::npos);
  const fast::FastViewReader Reader(Image, Functions);
  auto Page = Reader.read(Entry + 8);
  ASSERT_TRUE(static_cast<bool>(Page)) << llvm::toString(Page.takeError());
  if (*Page)
    EXPECT_NE(Ignored.find((*Page)->Text), std::string::npos) << (*Page)->Text;
  // Reading the leaf and its exact caller must not give a subsequent
  // single-body request any evidence from the other body.
  for (auto At : {Entry, Entry + 8, Entry}) {
    fast::FastDecompileOutput Standalone;
    ASSERT_FALSE(static_cast<bool>(
        fast::fastDecompileFunction(Image, Functions, At, Standalone)));
    ASSERT_EQ(Standalone.Functions.size(), 1u);
    fast::FastDecompileOutput Local;
    auto LocalError = Reader.readLocal(At, Local);
    ASSERT_FALSE(bool(LocalError)) << llvm::toString(std::move(LocalError));
    ASSERT_EQ(Local.Functions.size(), 1u);
    EXPECT_EQ(Local.Functions.front().Entry, At);
    EXPECT_EQ(Local.Functions.front().Text, Standalone.Functions.front().Text);
  }

  // An analyst's declaration of the leaf is not a kernel default.
  StatedFunctions User;
  StatedFunction Signature;
  Signature.Returns = Result::Nothing;
  const auto Regs = getTargetRegInfo(Arch::AArch64)
                        .integerArgumentLayout(BinaryFormat::Raw)
                        .Registers;
  for (unsigned I = 0; I < 2; ++I) {
    StatedArgument Arg;
    Arg.At = static_cast<uint32_t>(Regs[I]);
    Arg.Bytes = 8;
    Signature.Arguments.push_back(Arg);
  }
  User.add(Entry, std::move(Signature));
  std::string Declared;
  llvm::raw_string_ostream OS(Declared);
  ASSERT_FALSE(static_cast<bool>(
      fast::fastDecompile(Image, Functions, OS, nullptr, nullptr, &User)));
  EXPECT_EQ(Declared.find("/* unused */"), std::string::npos) << Declared;
  Image.BytePatchRanges.emplace_back(Entry, 4);
  EXPECT_EQ(fasttest::decompile(Image, Functions).find("/* unused */"),
            std::string::npos);

  // A value the caller explicitly writes is still part of this call.
  const auto Set = Decode(Clear, 0xaa1f03e1); // mov x1, xzr
  expectHas(Set, "query",
            {"uint32_t query(void *x0 /* ptr */)", "leaf(x0, 0);"});
  EXPECT_EQ(Set.find("/* unused */"), std::string::npos) << Set;
  // Reading the register in either body still contradicts the caller's
  // declaration. Its second parameter must survive.
  constexpr uint32_t Indirect = 0xd61f0120; // br x9
  for (const auto &Used :
       {Decode(Clear, Save), Decode(Save, Nop), Decode(Indirect, Nop)}) {
    const auto Function = functionText(Used, "query");
    const auto Heading = Function.substr(0, Function.find('\n'));
    EXPECT_NE(Heading.find(", "), std::string::npos) << Used;
    EXPECT_NE(Heading.find("x1)"), std::string::npos) << Used;
  }
}

TEST(FastPrototype, RecordMemberAccessDoesNotRetypeTheReceiver) {
  constexpr va_t Entry = 0x401000;
  for (bool Record : {false, true}) {
    // ldr w0, [x0]; ret
    const uint8_t Code[]{0x00, 0x00, 0x40, 0xb9, 0xc0, 0x03, 0x5f, 0xd6};
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {4, true};
    D.Parameters = {{{8, false, true, Record}, "owner"}};
    Kernel->ScalarDefinitions.emplace_back(Entry, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    const auto Text = fasttest::decompile(Image, {{Entry, "read_value"}});
    const auto *Param =
        Record ? "void *x0 /* owner */" : "uint32_t *x0 /* owner */";
    EXPECT_NE(Text.find(Param), std::string::npos) << Text;
    const auto *Load = Record ? "*(uint32_t *)x0" : "*x0";
    EXPECT_NE(Text.find(Load), std::string::npos) << Text;
  }
}

TEST(FastPrototype, KernelBTFPointerResultUsesTheIncomingPointer) {
  constexpr va_t Entry = 0x401000;
  // mov x0, x1; ret
  const uint8_t Code[]{0xe0, 0x03, 0x01, 0xaa, 0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {8, false, true};
  D.Parameters = {{{8, false, true}, "left"}, {{8, false, true}, "right"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, std::move(D));
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text = fasttest::decompile(Image, {{Entry, "choose_right"}});
  EXPECT_NE(Text.find("void *choose_right("), std::string::npos) << Text;
  EXPECT_NE(Text.find("return x1;"), std::string::npos) << Text;
}

TEST(FastPrototype, KernelPointerCopiedToAnIntegerCursorKeepsItsBits) {
  constexpr va_t Entry = 0x401000;
  const uint8_t Code[]{
      0xa1, 0x00, 0x00, 0xb4, // cbz x1, done
      0xe8, 0x03, 0x00, 0xaa, // mov x8, x0
      0x1f, 0x15, 0x00, 0x38, // loop: strb wzr, [x8], #1
      0x21, 0x04, 0x00, 0xf1, // subs x1, x1, #1
      0xc1, 0xff, 0xff, 0x54, // b.ne loop
      0xc0, 0x03, 0x5f, 0xd6, // done: ret
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {8, false, true};
  D.Parameters = {{{8, false, true}, "buffer"}, {{8, false, false}, "size"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, std::move(D));
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text = fasttest::decompile(Image, {{Entry, "clear_bytes"}});
  EXPECT_NE(Text.find("void *clear_bytes("), std::string::npos) << Text;
  EXPECT_NE(Text.find("x8 = (uint64_t)x0;"), std::string::npos) << Text;
  EXPECT_NE(Text.find("return x0;"), std::string::npos) << Text;
}

TEST(FastPrototype, KernelParametersKeepTheirTypesWhenTheLoopReusesThem) {
  constexpr va_t Entry = 0x401000;
  constexpr va_t Next = Entry + 20;
  const uint8_t Code[]{
      0x81, 0x00, 0x00, 0xb4, // cbz x1, done
      0x1f, 0x14, 0x00, 0x38, // loop: strb wzr, [x0], #1
      0x21, 0x04, 0x00, 0xf1, // subs x1, x1, #1
      0xc1, 0xff, 0xff, 0x54, // b.ne loop
      0xc0, 0x03, 0x5f, 0xd6, // done: ret
      0x81, 0x00, 0x00, 0xb4, // cbz x1, end
      0x00, 0x00, 0x40, 0xf9, // next: ldr x0, [x0]
      0x21, 0x04, 0x00, 0xf1, // subs x1, x1, #1
      0xc1, 0xff, 0xff, 0x54, // b.ne next
      0xc0, 0x03, 0x5f, 0xd6, // end: ret
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {8, false, true};
  D.Parameters = {{{8, false, true}, "buffer"}, {{8, true, false}, "count"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, D);
  Kernel->ScalarDefinitions.emplace_back(Next, std::move(D));
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text =
      fasttest::decompile(Image, {{Entry, "clear_end"}, {Next, "walk_nodes"}});
  // Incrementing a byte cursor keeps it a pointer. Replacing x0 with
  // a loaded word needs an integer cell and a separate typed input.
  EXPECT_NE(Text.find("void *clear_end(uint8_t *x0"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("void *walk_nodes(void *in_x0"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("int64_t in_x1"), std::string::npos) << Text;
  EXPECT_NE(Text.find("uint64_t x0 = (uint64_t)in_x0;"), std::string::npos)
      << Text;
  EXPECT_NE(Text.find("uint64_t x1 = (uint64_t)in_x1;"), std::string::npos)
      << Text;
}

TEST(FastPrototype, KernelRegisterWidthsFollowTheIncomingValueAtAJoin) {
  constexpr va_t Entry = 0x401000;
  const uint8_t Code[]{
      0x60, 0x00, 0x00, 0x34, // cbz w0, other
      0x20, 0x00, 0x40, 0xf9, // ldr x0, [x1]
      0x02, 0x00, 0x00, 0x14, // b join
      0x20, 0x04, 0x40, 0xf9, // other: ldr x0, [x1, #8]
      0x00, 0x00, 0x40, 0xf9, // join: ldr x0, [x0]
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0x40, 0x00, 0x00, 0x34, // cbz w0, read
      0x20, 0x00, 0x40, 0xf9, // ldr x0, [x1]
      0x00, 0x00, 0x40, 0xf9, // read: ldr x0, [x0]
      0xc0, 0x03, 0x5f, 0xd6, // ret
      0x00, 0x00, 0x40, 0x39, // ldrb w0, [x0]
      0xc0, 0x03, 0x5f, 0xd6, // ret
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {8, false, false};
  D.Parameters = {{{4, true, false}, "index"}, {{8, false, true}, "table"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, D);
  Kernel->ScalarDefinitions.emplace_back(Entry + 24, D);
  D.Result = {4, false, false};
  D.Parameters = {{{8, false, false}, "address"}};
  Kernel->ScalarDefinitions.emplace_back(Entry + 40, std::move(D));
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text = fasttest::decompile(Image, {{Entry, "both_replace"},
                                                {Entry + 24, "one_keeps"},
                                                {Entry + 40, "numeric"}});
  EXPECT_NE(Text.find("both_replace(int32_t in_x0"), std::string::npos) << Text;
  EXPECT_NE(Text.find("uint64_t x0 = (uint64_t)(uint32_t)in_x0;"),
            std::string::npos)
      << Text;
  // A single path carrying the incoming upper half prevents narrowing.
  EXPECT_NE(Text.find("one_keeps(uint64_t x0"), std::string::npos) << Text;
  EXPECT_NE(Text.find("numeric(uint64_t x0"), std::string::npos) << Text;
}

TEST(FastPrototype, KernelArgumentCanBeMaskedByAnUnsignedLoad) {
  constexpr va_t Entry = 0x401000;
  const auto Decode = [&](uint8_t Bytes, uint32_t Load, uint32_t Op,
                          uint32_t Before = 0xd503201f) {
    // Load the mask from x1, optionally shift w0, then combine the words.
    uint8_t Code[16];
    writeLE<uint32_t>(Code, Load);
    writeLE<uint32_t>(Code + 4, Before);
    writeLE<uint32_t>(Code + 8, Op);
    writeLE<uint32_t>(Code + 12, 0xd65f03c0); // ret
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {4, false, false};
    D.Parameters = {{{Bytes, false, false}, "id"}, {{8, false, true}, "mask"}};
    Kernel->ScalarDefinitions.emplace_back(Entry, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::decompile(Image, {{Entry, "masked"}});
  };
  constexpr uint32_t Byte = 0x39400028;   // ldrb w8, [x1]
  constexpr uint32_t Half = 0x79400028;   // ldrh w8, [x1]
  constexpr uint32_t Signed = 0x79c00028; // ldrsh w8, [x1]
  constexpr uint32_t And = 0x0a080000;    // and w0, w0, w8
  for (auto Op : {And, 0x0a000100u}) {    // or and w0, w8, w0
    expectHas(Decode(1, Byte, Op), "masked", {"masked(uint8_t "});
    expectHas(Decode(2, Half, Op), "masked", {"masked(uint16_t "});
    expectHas(Decode(1, Half, Op), "masked", {"masked(uint32_t "});
    expectHas(Decode(2, Signed, Op), "masked", {"masked(uint32_t "});
  }
  // An OR can retain every high bit. Shifting before the AND moves
  // bit 16 down into the halfword and keeps it observable too.
  expectHas(Decode(2, Half, 0x2a080000), "masked", {"masked(uint32_t "});
  expectHas(Decode(2, Half, And, 0x53017c00), "masked", {"masked(uint32_t "});
}

TEST(FastPrototype, KernelNarrowInputFollowsAWordCopyToALaterTest) {
  constexpr va_t Entry = 0x401000;
  // mov w9,w0; cbz x1,test; str wzr,[x1]; test: tbz w9,#bit,zero.
  // Test a bit of the copy after the join on either side of the declared width.
  const auto Decode = [&](uint8_t Bytes, unsigned Low, unsigned High,
                          uint32_t Compute = 0x2a0003e9) {
    uint8_t Code[]{0xe9, 0x03, 0x00, 0x2a, 0x41, 0x00, 0x00, 0xb4, 0x3f, 0x00,
                   0x00, 0xb9, 0x69, 0x00, 0x00, 0x36, 0x20, 0x00, 0x80, 0x52,
                   0xc0, 0x03, 0x5f, 0xd6, 0x00, 0x00, 0x80, 0x52, 0xc0, 0x03,
                   0x5f, 0xd6, 0xe9, 0x03, 0x00, 0x2a, 0x41, 0x00, 0x00, 0xb4,
                   0x3f, 0x00, 0x00, 0xb9, 0x69, 0x00, 0x68, 0x36, 0x20, 0x00,
                   0x80, 0x52, 0xc0, 0x03, 0x5f, 0xd6, 0x00, 0x00, 0x80, 0x52,
                   0xc0, 0x03, 0x5f, 0xd6,
                   // mov w0, #0x2001; mov x1, xzr; bl wide_test; ret
                   0x20, 0x00, 0x84, 0x52, 0xe1, 0x03, 0x1f, 0xaa, 0xf6, 0xff,
                   0xff, 0x97, 0xc0, 0x03, 0x5f, 0xd6};
    writeLE<uint32_t>(Code, Compute);
    writeLE<uint32_t>(Code + 32, Compute);
    Code[14] = static_cast<uint8_t>(Low << 3);
    Code[46] = static_cast<uint8_t>(High << 3);
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {4, false, false};
    D.Parameters = {{{Bytes, false, false}, "flag"}, {{8, false, true}, "ptr"}};
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    Kernel->ScalarDefinitions.emplace_back(Entry + 32, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::decompile(Image, {{Entry, "low_test"},
                                       {Entry + 32, "wide_test"},
                                       {Entry + 64, "read_high"}});
  };
  const auto Text = Decode(1, 0, 13);
  expectHas(Text, "low_test", {"low_test(uint8_t x0", "x9 = x0;", "x9 & 1"});
  expectHas(Text, "wide_test", {"wide_test(uint32_t x0", "x9 >> 0xd"});
  expectHas(Text, "read_high", {"wide_test(0x2001, "});
  const auto Byte = Decode(1, 7, 8);
  expectHas(Byte, "low_test", {"low_test(uint8_t x0", "x9 >> 7"});
  expectHas(Byte, "wide_test", {"wide_test(uint32_t x0", "x9 >> 8"});
  const auto Half = Decode(2, 15, 16);
  expectHas(Half, "low_test", {"low_test(uint16_t x0", "x9 >> 0xf"});
  expectHas(Half, "wide_test", {"wide_test(uint32_t x0", "x9 >> 0x10"});

  // The low byte of a W operation still depends only on the low
  // input bytes. Bit 8 can depend on both high bits and a carry.
  for (uint32_t Op : {
           0x11001c09u, // add w9, w0, #7
           0x51000409u, // sub w9, w0, #1
           0x4b0003e9u, // neg w9, w0
           0x2a2003e9u, // mvn w9, w0
           0x1b017c09u, // mul w9, w0, w1
           0x0a010009u, // and w9, w0, w1
           0x2a010009u, // orr w9, w0, w1
           0x4a010009u, // eor w9, w0, w1
       }) {
    SCOPED_TRACE(Op);
    const auto Math = Decode(1, 7, 8, Op);
    expectHas(Math, "low_test", {"low_test(uint8_t "});
    expectHas(Math, "wide_test", {"wide_test(uint32_t "});
  }
  // asr w9, w0, #1 brings bit 8 into the low byte.
  const auto Shift = Decode(1, 6, 7, 0x13017c09);
  expectHas(Shift, "low_test", {"low_test(uint8_t "});
  expectHas(Shift, "wide_test", {"wide_test(uint32_t "});
}

TEST(FastPrototype, KernelLookupChecksTheAddressBeforeTheLoadedBits) {
  constexpr va_t Entry = 0x401000;
  const auto Decode = [&](uint32_t Mask, bool Indirect) {
    uint8_t Code[20]{};
    size_t Offset = 0;
    // eor w8,w0,w2; and w8,w8,#mask
    // ldrb w8,[x1,x8]; and w0,w8,#1, or
    // ldr x8,[x1,x8,lsl #3]; ldrb w0,[x8]
    for (uint32_t Word :
         {0x4a020008u, Mask, Indirect ? 0xf8687828u : 0x38686828u,
          Indirect ? 0x39400100u : 0x12000100u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {4, false, false};
    D.Parameters = {{{1, false, false}, "index"},
                    {{8, false, true}, "table"},
                    {{4, false, false}, "key"}};
    Kernel->ScalarDefinitions.emplace_back(Entry, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::decompile(Image, {{Entry, "lookup"}});
  };
  for (bool Indirect : {false, true}) {
    const auto Byte = Decode(0x12001d08, Indirect); // and w8,w8,#0xff
    expectHas(Byte, "lookup", {"lookup(uint8_t ", "/* index */"});
    const auto Wide = Decode(0x12002108, Indirect); // and w8,w8,#0x1ff
    expectHas(Wide, "lookup", {"/* index */"});
    EXPECT_EQ(Wide.find("lookup(uint8_t "), std::string::npos) << Wide;
  }
}

TEST(FastPrototype, KernelCallReplacesANarrowInputBeforeTheReturn) {
  constexpr va_t Entry = 0x401000, Allocate = Entry + 28;
  const auto Decode = [&](uint32_t Guard, uint32_t Scale, uint32_t Empty) {
    uint8_t Code[36]{};
    size_t Offset = 0;
    for (uint32_t Word : {// cbz w0,empty; ubfiz x0,x0,#3,#32; mov w1,#4
                          Guard, Scale, 0x52800081u,
                          // bl allocate; b done; empty: mov x0,xzr; done: ret
                          0x94000004u, 0x14000002u, Empty, 0xd65f03c0u,
                          // allocate: add x0,x0,x1; ret
                          0x8b010000u, 0xd65f03c0u}) {
      writeLE<uint32_t>(Code + Offset, Word);
      Offset += 4;
    }
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Entry = Entry;
    Image.Format = BinaryFormat::Raw;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       std::begin(Code), std::end(Code));
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Result = {8, false, true};
    D.Parameters = {{{4, false, false}, "count"}};
    Kernel->ScalarDefinitions.emplace_back(Entry, D);
    D.Parameters = {{{8, false, false}, "bytes"}, {{4, false, false}, "flags"}};
    Kernel->ScalarDefinitions.emplace_back(Allocate, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::decompile(Image,
                               {{Entry, "reserve"}, {Allocate, "allocate"}});
  };
  constexpr uint32_t WordTest = 0x340000a0, WordScale = 0xd37d7c00,
                     Null = 0xaa1f03e0;
  // The call takes the low 32 bits, scaled to bytes. Its pointer result
  // reaches the return in x0. It is independent of the incoming high bits.
  const auto Text = Decode(WordTest, WordScale, Null);
  expectHas(Text, "*reserve",
            {"void *reserve(uint32_t in_x0 /* count */)",
             "allocate((x0 & 0xffffffff) << 3, 4)", "return 0;"});
  expectHas(Text, "*allocate", {"void *allocate(uint64_t x0 /* bytes */"});

  // A wide test, a wide call argument or an unchanged path to the
  // return still observes the original high bits.
  constexpr uint32_t FullTest = 0xb40000a0, FullScale = 0xd37df000,
                     Nop = 0xd503201f;
  for (const auto &Wide :
       {Decode(FullTest, WordScale, Null), Decode(WordTest, FullScale, Null),
        Decode(WordTest, WordScale, Nop)})
    expectHas(Wide, "*reserve", {"void *reserve(uint64_t x0 /* count */)"});
}

TEST(FastPrototype, KernelVoidCallLeavesAPointerForALaterLoad) {
  constexpr va_t Entry = 0x401000;
  constexpr uint32_t Words[] = {
      0xb900001f, // str wzr, [x0]
      0xd65f03c0, // ret
      0xd503201f, // nop
      0x97fffffd, // bl clear_first
      0xb9400400, // ldr w0, [x0, #4]
      0xd65f03c0, // ret
  };
  std::vector<uint8_t> Code;
  for (uint32_t Word : Words)
    for (unsigned Shift = 0; Shift != 32; Shift += 8)
      Code.push_back(static_cast<uint8_t>(Word >> Shift));

  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::Raw;
  Image.Entry = Entry + 8;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Parameters = {{{8, false, true}, "ptr"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, D);
  D.Result = {4, false, false};
  Kernel->ScalarDefinitions.emplace_back(Entry + 8, std::move(D));
  Image.AArch64LinuxKernel = std::move(Kernel);

  // The summary first allows a call to replace x0. With the final facts
  // the argument survives the call and supplies the address of the load.
  const auto Text = fasttest::decompile(
      Image, {{Entry, "clear_first"}, {Entry + 8, "read_second"}});
  expectHas(Text, "read_second", {"clear_first(x0);", "x0 + 4"});
  EXPECT_EQ(Text.find("= clear_first("), std::string::npos) << Text;
}

TEST(FastPrototype, KernelInputsCanSurviveADirectCall) {
  constexpr va_t Entry = 0x401000;
  const std::vector<std::pair<va_t, std::string>> Functions{
      {Entry, "save"}, {Entry + 8, "helper"}, {Entry + 20, "query"}};
  const auto Decode = [&](bool NeedsName, uint32_t BeforeCall,
                          bool Known = true) {
    constexpr uint32_t Ret = 0xd65f03c0;
    const uint32_t Words[]{
        NeedsName ? 0xf9000001u : 0xf900001fu,
        Ret, // str x1 or xzr, [x0]
        BeforeCall,
        0x97fffffd,
        Ret, // bl save
        0xd503201f,
        0x97fffffc,
        0x528000e0,
        Ret, // bl helper; mov w0, #7
    };
    std::vector<uint8_t> Code;
    for (uint32_t W : Words)
      for (unsigned Shift = 0; Shift != 32; Shift += 8)
        Code.push_back(static_cast<uint8_t>(W >> Shift));
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::Raw;
    Image.Entry = Entry + 20;
    fasttest::mapBytes(Image, ".text", Entry,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
    types::BTFScalarDefinition D;
    D.Parameters = {{{8, false, true}, "ptr"}};
    if (NeedsName)
      D.Parameters.push_back({{8, false, true}, "name"});
    if (Known)
      Kernel->ScalarDefinitions.emplace_back(Entry, D);
    if (!NeedsName)
      D.Parameters.push_back({{8, false, true}, "name"});
    Kernel->ScalarDefinitions.emplace_back(Entry + 8, D);
    D.Parameters.pop_back();
    D.Result = {4, false, false};
    Kernel->ScalarDefinitions.emplace_back(Entry + 20, std::move(D));
    Image.AArch64LinuxKernel = std::move(Kernel);
    return fasttest::decompile(Image, Functions);
  };
  constexpr uint32_t Nop = 0xd503201f;
  const auto Unused = Decode(false, Nop);
  expectHas(
      Unused, "query",
      {"uint32_t query(void *x0 /* ptr */)", "helper(x0, /* unused */ x1);"});
  expectHas(Unused, "helper", {"save(x0);"});
  // A forwarded value, an explicit read, and an untyped destination
  // each keep the extra register alive.
  for (const auto &Text : {Decode(true, Nop), Decode(false, 0xf9000001),
                           Decode(false, Nop, false)})
    EXPECT_EQ(Text.find("/* unused */ x1"), std::string::npos) << Text;
}

TEST(FastPrototype, KernelRecordAddressAndReassignedRegisterAreSeparate) {
  constexpr va_t Entry = 0x401000;
  const uint8_t Code[]{
      0x08, 0x04, 0x40, 0xf9, // ldr x8, [x0, #8]
      0x48, 0x00, 0x00, 0xb4, // cbz x8, done
      0xe0, 0x00, 0x80, 0xd2, // mov x0, #7
      0xc0, 0x03, 0x5f, 0xd6, // done: ret
  };
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::vector<std::pair<va_t, std::string>> Functions{{Entry, "lookup"}};
  const auto Flat = fasttest::decompile(Image, Functions);
  expectHas(Flat, "lookup", {"lookup(uint64_t x0)"});
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Image.AArch64LinuxKernel = Kernel;
  const auto Split = fasttest::decompile(Image, Functions);
  expectHas(Split, "lookup",
            {"lookup(void *in_x0)", "uint64_t x0 = (uint64_t)in_x0;"});
  // An explicit integer address is still an integer.
  types::BTFScalarDefinition D;
  D.Result = {8, false, false};
  D.Parameters = {{{8, false, false}, "address"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, std::move(D));
  const auto Number = fasttest::decompile(Image, Functions);
  expectHas(Number, "lookup", {"lookup(uint64_t x0 /* address */)"});
}

TEST(FastPrototype, KernelCallCannotResumeIntoAlternativeStorage) {
  constexpr va_t Entry = 0x401000;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  std::vector<uint8_t> Code;
  for (uint32_t Word : {
           0x94000004u, // bl stop_here
           0xf8bfc388u, // ldapr x8, [x28]
           0xf8bfc388u, // ldapr x8, [x28]
           0xd65f03c0u, // next_body: ret
           0xd503201fu, // stop_here: nop
           0x17ffffffu, // b stop_here
       }) {
    Code.resize(Code.size() + 4);
    writeLE<uint32_t>(&Code[Code.size() - 4], Word);
  }
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  const std::vector<std::pair<va_t, std::string>> Functions = {
      {Entry, "start_here"},
      {Entry + 12, "next_body"},
      {Entry + 16, "stop_here"}};
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Image.AArch64LinuxKernel = Kernel;
  // Exactly the same code can be a real continuation in the absence
  // of any alternative record.
  const auto Ordinary = fasttest::decompile(Image, Functions);
  expectHas(Ordinary, "start_here", {"goto next_body"});
  Kernel->ReplacementRanges.emplace_back(Entry + 4, Entry + 12);
  Image.DataInCode.insert(Entry + 4);
  Image.DataInCode.insert(Entry + 8);
  const auto Stored = fasttest::decompile(Image, Functions);
  expectHas(Stored, "start_here", {"stop_here(", "// does not return"});
  EXPECT_EQ(functionText(Stored, "start_here").find("goto next_body"),
            std::string::npos)
      << Stored;
}

TEST(FastPrototype, KernelInputDependsOnTheObservedReturnOrCallArgument) {
  constexpr va_t Entry = 0x401000;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  std::vector<uint8_t> Code;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  std::vector<std::pair<va_t, std::string>> Functions;
  const auto Add = [&](const char *Name, uint8_t ResultBytes, uint8_t First,
                       bool Two, std::initializer_list<uint32_t> Words) {
    const auto Start = Entry + Code.size();
    Functions.emplace_back(Start, Name);
    types::BTFScalarDefinition D;
    D.Result = {ResultBytes, false, false};
    D.Parameters = {{{First, false, false}, "value"}};
    if (Two)
      D.Parameters.push_back({{4, false, false}, "test"});
    Kernel->ScalarDefinitions.emplace_back(Start, std::move(D));
    for (uint32_t W : Words) {
      Code.resize(Code.size() + 4);
      writeLE<uint32_t>(&Code[Code.size() - 4], W);
    }
  };
  constexpr uint32_t Ret = 0xd65f03c0;
  // cbz w1, return; add w0, w0, #7; return: ret
  // Taking the branch returns x0 unchanged. The second function
  // returns the whole register.
  for (const uint8_t Width : {4, 8})
    Add(Width == 4 ? "word_result" : "wide_result", Width, 4, true,
        {0x34000041, 0x11001c00, Ret});
  // cmp w1 (or w0), #0; csel w9, w0, w1, eq; ubfx w0, w9, #7, #1
  // A narrow selection cannot hide a full-width read in its condition.
  Add("narrow_arm", 4, 1, true, {0x7100003f, 0x1a810009, 0x53071d20, Ret});
  Add("wide_condition", 4, 1, true, {0x7100001f, 0x1a810009, 0x53071d20, Ret});
  // add w0, w0, #7; bl sink; ret. Each sink claims to take a byte.
  // The second instead extracts bit 8 of the sum, so keep all 32 bits.
  Add("pass_byte", 4, 1, false, {0x11001c00, 0x94000002, Ret});
  Add("byte_sink", 4, 1, false, {0x53071c00, Ret});
  Add("pass_word", 4, 1, false, {0x11001c00, 0x94000002, Ret});
  Add("word_sink", 4, 1, false, {0x53082000, Ret});
  // uxtb w0, w0; bl word_sink; ret. The explicit conversion before
  // the same call leaves no dependency on high input bits.
  Add("pass_low", 4, 1, false, {0x53001c00, 0x97fffffd, Ret});

  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     Code.data(), Code.data() + Code.size());
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text = fasttest::decompile(Image, Functions);
  expectHas(Text, "word_result", {"uint32_t word_result(uint32_t "});
  expectHas(Text, "wide_result", {"uint64_t wide_result(uint64_t "});
  expectHas(Text, "narrow_arm", {"narrow_arm(uint8_t "});
  expectHas(Text, "wide_condition", {"wide_condition(uint32_t "});
  expectHas(Text, "pass_byte", {"pass_byte(uint8_t ", "byte_sink("});
  expectHas(Text, "pass_word", {"pass_word(uint32_t ", "word_sink("});
  expectHas(Text, "pass_low", {"pass_low(uint8_t ", "word_sink("});
  expectHas(Text, "byte_sink", {"byte_sink(uint8_t "});
  expectHas(Text, "word_sink", {"word_sink(uint32_t "});
}

TEST(FastPrototype, KernelInputAndItsStackSlotCanDifferInSign) {
  constexpr va_t Entry = 0x401000;
  // Spill and reload w0. The first leaf shifts it logically and the
  // second arithmetically, each opposite to the incoming sign.
  const uint8_t Code[]{
      0xff, 0x43, 0x00, 0xd1, 0xe0, 0x0f, 0x00, 0xb9, 0xe0, 0x0f, 0x40, 0xb9,
      0x00, 0x7c, 0x03, 0x53, 0xff, 0x43, 0x00, 0x91, 0xc0, 0x03, 0x5f, 0xd6,
      0xff, 0x43, 0x00, 0xd1, 0xe0, 0x0f, 0x00, 0xb9, 0xe0, 0x0f, 0x40, 0xb9,
      0x00, 0x7c, 0x03, 0x13, 0xff, 0x43, 0x00, 0x91, 0xc0, 0x03, 0x5f, 0xd6};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {4, false, false};
  D.Parameters = {{{4, true, false}, "input"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, D);
  D.Parameters = {{{4, false, false}, "input"}};
  Kernel->ScalarDefinitions.emplace_back(Entry + 24, std::move(D));
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text = fasttest::decompile(
      Image, {{Entry, "as_bits"}, {Entry + 24, "as_signed"}});
  expectHas(Text, "as_bits",
            {"as_bits(int32_t in_x0", "uint32_t local_4 = (uint32_t)in_x0;",
             "local_4 >> 3"});
  expectHas(Text, "as_signed",
            {"as_signed(uint32_t in_x0", "int32_t local_4 = (int32_t)in_x0;",
             "local_4 >> 3"});
}

TEST(FastPrototype, KernelSignedInputsKeepTheMachinesShiftAndResultWidth) {
  constexpr va_t Entry = 0x401000;
  // lsr w0,w0,#3; ret. asr w0,w0,#3; ret. b to the second leaf.
  // The last function returns the zero-extended register, even for a
  // negative input on which the second leaf returns a negative int.
  const uint8_t Code[]{0x00, 0x7c, 0x03, 0x53, 0xc0, 0x03, 0x5f,
                       0xd6, 0x00, 0x7c, 0x03, 0x13, 0xc0, 0x03,
                       0x5f, 0xd6, 0xfe, 0xff, 0xff, 0x17};
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Entry = Entry;
  Image.Format = BinaryFormat::Raw;
  fasttest::mapBytes(Image, ".text", Entry,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  types::BTFScalarDefinition D;
  D.Result = {4, true, false};
  D.Parameters = {{{4, true, false}, "value"}};
  Kernel->ScalarDefinitions.emplace_back(Entry, D);
  Kernel->ScalarDefinitions.emplace_back(Entry + 8, D);
  D.Result = {8, false, false};
  Kernel->ScalarDefinitions.emplace_back(Entry + 16, D);
  Image.AArch64LinuxKernel = std::move(Kernel);
  const auto Text = fasttest::decompile(Image, {{Entry, "logical_shift"},
                                                {Entry + 8, "signed_shift"},
                                                {Entry + 16, "wide_result"}});
  expectHas(Text, "logical_shift",
            {"int32_t logical_shift(int32_t ", "(uint32_t)", ">> 3"});
  expectHas(Text, "signed_shift", {"int32_t signed_shift(int32_t ", ">> 3"});
  EXPECT_EQ(functionText(Text, "signed_shift").find("(uint32_t)"),
            std::string::npos)
      << Text;
  expectHas(Text, "wide_result",
            {"uint64_t wide_result(", "(uint32_t)signed_shift("});
}

// A page of the text says of every function, and of every call, what the
// whole text says, and so does a function read alone where that is enough.
TEST(FastPrototype, EveryViewSaysTheSame) {
  StatedFunctions Stated;
  fill(Stated);
  Stated.add(ReadsMore, prototype(Result::Integer, 8, {8}));
  Stated.add(StoresAddress, prototype(Result::Nothing, 0, {8, 8}));
  const BinaryImage Image = fixtureImage();
  const auto Functions = fixtureFunctions();
  fast::FastDecompileOutput Whole;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, Functions, Whole, nullptr, nullptr, &Stated)));
  fast::FastViewPages Pages;
  ASSERT_FALSE(
      static_cast<bool>(Pages.read(Image, Functions, nullptr, &Stated)));
  ASSERT_EQ(Pages.Output.Functions.size(), Whole.Functions.size());
  EXPECT_EQ(Pages.Output.Heading, Whole.Heading);
  const fast::FastViewReader Reader(Image, Functions, &Stated);
  size_t Alone = 0;
  for (size_t I = 0; I < Whole.Functions.size(); ++I) {
    const fast::FastFunctionText &Want = Whole.Functions[I];
    EXPECT_EQ(Pages.Output.Functions[I].Text, Want.Text);
    fast::FastDecompileOutput Uncached;
    ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunction(
        Image, Functions, Want.Entry, Uncached, nullptr, nullptr, &Stated)));
    fast::FastDecompileOutput Local;
    auto LocalError = Reader.readLocal(Want.Entry, Local);
    ASSERT_FALSE(bool(LocalError)) << llvm::toString(std::move(LocalError));
    ASSERT_EQ(Local.Functions.size(), 1u);
    ASSERT_EQ(Uncached.Functions.size(), 1u);
    EXPECT_EQ(Local.Functions.front().Text, Uncached.Functions[0].Text);
    auto Single = Reader.read(Want.Entry);
    ASSERT_TRUE(static_cast<bool>(Single))
        << llvm::toString(Single.takeError());
    if (!*Single)
      continue;
    ++Alone;
    EXPECT_EQ((*Single)->Text, Want.Text);
  }
  EXPECT_NE(Alone, 0u);
}

} // namespace

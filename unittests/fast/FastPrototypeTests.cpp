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
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/TargetRegInfo.h"

#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <future>
#include <initializer_list>
#include <iterator>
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

//===- FastX86ElementTests.cpp - Vectors read whole in the fast text ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How the fast decompile route writes x86 integer vector code: an operation
/// on every element of a register named as one, or done on the one element
/// that is read; and a register that a function always writes whole kept in
/// one variable of its width.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include <cstdint>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Base = 0x401000;

// System V functions, each on a boundary of 16 bytes:
//
//   add_words:       movdqu (%rdi), %xmm2; paddw (%rsi), %xmm2;
//                    movdqu %xmm2, (%rdi); ret
//   add_first:       movdqu (%rdi), %xmm0; movdqu (%rsi), %xmm1;
//                    paddd %xmm1, %xmm0; movd %xmm0, %eax; ret
//   between:         movdqu (%rdi), %xmm2; pminub (%rsi), %xmm2;
//                    pmaxsw (%rdx), %xmm2; movdqu %xmm2, (%rdi); ret
//   shifts:          movdqu (%rdi), %xmm2; pslld $3, %xmm2; psrlw $2, %xmm2;
//                    psrad $5, %xmm2; movdqu %xmm2, (%rdi); ret
//   compares:        movdqu (%rdi), %xmm2; movdqu (%rsi), %xmm3;
//                    pcmpeqb %xmm3, %xmm2; pcmpgtd %xmm2, %xmm3;
//                    movdqu %xmm3, (%rdi); ret
//   widens:          movdqu (%rdi), %xmm2; pxor %xmm3, %xmm3;
//                    movdqa %xmm2, %xmm4; punpcklbw %xmm3, %xmm2;
//                    punpckhbw %xmm3, %xmm4; paddw %xmm4, %xmm2;
//                    pshufd $0x1b, %xmm2, %xmm2; movdqu %xmm2, (%rdi); ret
//   same_everywhere: pcmpeqd %xmm2, %xmm2; psrld $31, %xmm2;
//                    movdqu %xmm2, (%rdi); ret
//   pair:            movq (%rdi), %xmm2; movq (%rsi), %xmm3;
//                    psubd %xmm3, %xmm2; movq %xmm2, (%rdi); ret
//   sum_rows:        vpxor %xmm2, %xmm2, %xmm2; 1: vpaddd (%rdi), %ymm2, %ymm2;
//                    addq $32, %rdi; decl %esi; jne 1b; vmovdqu %ymm2, (%rdx);
//                    vzeroupper; ret
//   swap_rows:       vmovdqu (%rdi), %ymm2; vmovdqu (%rsi), %ymm3;
//                    testl %edx, %edx; je 1f; vmovdqa %ymm2, %ymm4;
//                    vmovdqa %ymm3, %ymm2; vmovdqa %ymm4, %ymm3;
//                    1: vmovdqu %ymm2, (%rdi); vmovdqu %ymm3, (%rsi);
//                    vzeroupper; ret
//   low_half:        vmovdqu (%rdi), %ymm2; testl %edx, %edx; je 1f;
//                    vmovlps (%rsi), %xmm2, %xmm2; 1: vmovdqu %xmm2, (%rdi);
//                    vzeroupper; ret
//   put_low:         movdqu (%rdi), %xmm2; testl %edx, %edx; je 1f;
//                    movlps (%rsi), %xmm2; 1: movdqu %xmm2, (%rdi); ret
//   first_number:    vmovups (%rdi), %xmm2; testl %edx, %edx; je 1f;
//                    vmovups (%rsi), %xmm2; 1: vaddss (%rcx), %xmm2, %xmm3;
//                    vmovss %xmm3, (%rdi); ret
//   takes_vector:    testl %edi, %edi; je 1f; vpaddd %xmm2, %xmm2, %xmm2;
//                    1: vmovdqu %xmm2, (%rsi); ret
//   wide_loop:       vpxor %xmm2, %xmm2, %xmm2; vmovdqu64 (%rsi), %zmm3;
//                    1: vpsubd (%rdi), %zmm2, %zmm2;
//                    vpxorq %zmm3, %zmm2, %zmm2; addq $64, %rdi; decl %edx;
//                    jne 1b; vextracti64x4 $1, %zmm2, %ymm4;
//                    vpaddd %ymm4, %ymm2, %ymm2; vmovdqu %ymm2, (%rsi);
//                    vzeroupper; ret
//   products:        movdqu (%rdi), %xmm2; movdqu (%rsi), %xmm3;
//                    pmuludq %xmm3, %xmm2; movdqu %xmm2, (%rdi); ret
//   signed_products: vmovdqu (%rdi), %ymm2; vpmuldq (%rsi), %ymm2, %ymm2;
//                    vmovdqu %ymm2, (%rdi); vzeroupper; ret
//   first_product:   movdqu (%rdi), %xmm2; movdqu (%rsi), %xmm3;
//                    pmuludq %xmm3, %xmm2; movq %xmm2, %rax; ret
//   equal_bytes:     movdqu (%rdi), %xmm2; movdqu (%rsi), %xmm3;
//                    pcmpeqb %xmm3, %xmm2; pmovmskb %xmm2, %eax; ret
//   all_equal:       vmovdqu (%rdi), %ymm2; vpcmpeqb (%rsi), %ymm2, %ymm2;
//                    vpmovmskb %ymm2, %ecx; xorl %eax, %eax; cmpl $-1, %ecx;
//                    sete %al; vzeroupper; ret
//   sign_bits:       movups (%rdi), %xmm2; movmskps %xmm2, %eax;
//                    movmskpd %xmm2, %ecx; shll $4, %ecx; orl %ecx, %eax; ret
//   wide_mask:       vmovdqu64 (%rdi), %zmm2; vpmovb2m %zmm2, %k1;
//                    kmovq %k1, %rax; ret
//   unequal_mask:    vmovdqu64 (%rdi), %zmm2; vpcmpneqb (%rsi), %zmm2, %k1;
//                    kmovq %k1, %rax; ret
//   less_masks:      kmovw %edx, %k2; vmovdqu64 (%rdi), %zmm2;
//                    vmovdqu64 (%rsi), %zmm3; vpcmpltud %zmm3, %zmm2, %k1{%k2};
//                    vpcmpgtq %zmm3, %zmm2, %k3; kmovw %k1, %eax;
//                    kmovb %k3, %ecx; addl %ecx, %eax; ret
//   zero_bytes:      vmovdqu64 (%rdi), %ymm18; vptestnmb %ymm18, %ymm18, %k0;
//                    kmovd %k0, %eax; ret
//   common_bits:     vmovdqu (%rdi), %ymm2; vptestmd (%rsi), %ymm2, %k1;
//                    kortestb %k1, %k1; setne %al; movzbl %al, %eax;
//                    vzeroupper; ret
//   copy_tail:       movq $-1, %rcx; bzhiq %rdx, %rcx, %rcx; kmovq %rcx, %k1;
//                    vmovdqu8 (%rsi), %zmm16{%k1}{z};
//                    vmovdqu8 %zmm16, (%rdi){%k1}; ret
//   copy_marked:     vmovdqu (%rdx), %xmm2; vpmaskmovd (%rsi), %xmm2, %xmm3;
//                    vpmaskmovd %xmm3, %xmm2, (%rdi); ret
//   sum_doubles:     vxorpd %xmm0, %xmm0, %xmm0;
//                    1: vaddpd (%rdi), %ymm0, %ymm0; addq $32, %rdi; decl %esi;
//                    jne 1b; vextractf128 $1, %ymm0, %xmm1;
//                    vaddpd %xmm1, %xmm0, %xmm0; testl %edx, %edx; je 2f;
//                    vaddsd (%rcx), %xmm0, %xmm0; 2: vzeroupper; ret
constexpr uint8_t Code[] = {
    0xf3, 0x0f, 0x6f, 0x17, 0x66, 0x0f, 0xfd, 0x16, 0xf3, 0x0f, 0x7f, 0x17,
    0xc3, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x6f, 0x07, 0xf3, 0x0f, 0x6f, 0x0e,
    0x66, 0x0f, 0xfe, 0xc1, 0x66, 0x0f, 0x7e, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xf3, 0x0f, 0x6f, 0x17, 0x66, 0x0f, 0xda, 0x16, 0x66, 0x0f, 0xee, 0x12,
    0xf3, 0x0f, 0x7f, 0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x6f, 0x17,
    0x66, 0x0f, 0x72, 0xf2, 0x03, 0x66, 0x0f, 0x71, 0xd2, 0x02, 0x66, 0x0f,
    0x72, 0xe2, 0x05, 0xf3, 0x0f, 0x7f, 0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x6f, 0x17, 0xf3, 0x0f, 0x6f, 0x1e,
    0x66, 0x0f, 0x74, 0xd3, 0x66, 0x0f, 0x66, 0xda, 0xf3, 0x0f, 0x7f, 0x1f,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xf3, 0x0f, 0x6f, 0x17, 0x66, 0x0f, 0xef, 0xdb, 0x66, 0x0f, 0x6f, 0xe2,
    0x66, 0x0f, 0x60, 0xd3, 0x66, 0x0f, 0x68, 0xe3, 0x66, 0x0f, 0xfd, 0xd4,
    0x66, 0x0f, 0x70, 0xd2, 0x1b, 0xf3, 0x0f, 0x7f, 0x17, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x66, 0x0f, 0x76, 0xd2, 0x66, 0x0f, 0x72, 0xd2, 0x1f, 0xf3, 0x0f, 0x7f,
    0x17, 0xc3, 0xcc, 0xcc, 0xf3, 0x0f, 0x7e, 0x17, 0xf3, 0x0f, 0x7e, 0x1e,
    0x66, 0x0f, 0xfa, 0xd3, 0x66, 0x0f, 0xd6, 0x17, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xc5, 0xe9, 0xef, 0xd2, 0xc5, 0xed, 0xfe, 0x17, 0x48, 0x83, 0xc7, 0x20,
    0xff, 0xce, 0x75, 0xf4, 0xc5, 0xfe, 0x7f, 0x12, 0xc5, 0xf8, 0x77, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc5, 0xfe, 0x6f, 0x17,
    0xc5, 0xfe, 0x6f, 0x1e, 0x85, 0xd2, 0x74, 0x0c, 0xc5, 0xfd, 0x6f, 0xe2,
    0xc5, 0xfd, 0x6f, 0xd3, 0xc5, 0xfd, 0x6f, 0xdc, 0xc5, 0xfe, 0x7f, 0x17,
    0xc5, 0xfe, 0x7f, 0x1e, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc5, 0xfe, 0x6f, 0x17,
    0x85, 0xd2, 0x74, 0x04, 0xc5, 0xe8, 0x12, 0x16, 0xc5, 0xfa, 0x7f, 0x17,
    0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x6f, 0x17, 0x85, 0xd2, 0x74, 0x03,
    0x0f, 0x12, 0x16, 0xf3, 0x0f, 0x7f, 0x17, 0xc3, 0xc5, 0xf8, 0x10, 0x17,
    0x85, 0xd2, 0x74, 0x04, 0xc5, 0xf8, 0x10, 0x16, 0xc5, 0xea, 0x58, 0x19,
    0xc5, 0xfa, 0x11, 0x1f, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x85, 0xff, 0x74, 0x04, 0xc5, 0xe9, 0xfe, 0xd2,
    0xc5, 0xfa, 0x7f, 0x16, 0xc3, 0xcc, 0xcc, 0xcc, 0xc5, 0xe9, 0xef, 0xd2,
    0x62, 0xf1, 0xfe, 0x48, 0x6f, 0x1e, 0x62, 0xf1, 0x6d, 0x48, 0xfa, 0x17,
    0x62, 0xf1, 0xed, 0x48, 0xef, 0xd3, 0x48, 0x83, 0xc7, 0x40, 0xff, 0xca,
    0x75, 0xec, 0x62, 0xf3, 0xfd, 0x48, 0x3b, 0xd4, 0x01, 0xc5, 0xed, 0xfe,
    0xd4, 0xc5, 0xfe, 0x7f, 0x16, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xf3, 0x0f, 0x6f, 0x17, 0xf3, 0x0f, 0x6f, 0x1e, 0x66, 0x0f, 0xf4, 0xd3,
    0xf3, 0x0f, 0x7f, 0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc5, 0xfe, 0x6f, 0x17,
    0xc4, 0xe2, 0x6d, 0x28, 0x16, 0xc5, 0xfe, 0x7f, 0x17, 0xc5, 0xf8, 0x77,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x6f, 0x17, 0xf3, 0x0f, 0x6f, 0x1e,
    0x66, 0x0f, 0xf4, 0xd3, 0x66, 0x48, 0x0f, 0x7e, 0xd0, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xf3, 0x0f, 0x6f, 0x17, 0xf3, 0x0f, 0x6f, 0x1e, 0x66, 0x0f, 0x74, 0xd3,
    0x66, 0x0f, 0xd7, 0xc2, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc5, 0xfe, 0x6f, 0x17,
    0xc5, 0xed, 0x74, 0x16, 0xc5, 0xfd, 0xd7, 0xca, 0x31, 0xc0, 0x83, 0xf9,
    0xff, 0x0f, 0x94, 0xc0, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x10, 0x17, 0x0f, 0x50, 0xc2, 0x66, 0x0f,
    0x50, 0xca, 0xc1, 0xe1, 0x04, 0x09, 0xc8, 0xc3, 0x62, 0xf1, 0xfe, 0x48,
    0x6f, 0x17, 0x62, 0xf2, 0x7e, 0x48, 0x29, 0xca, 0xc4, 0xe1, 0xfb, 0x93,
    0xc1, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x62, 0xf1, 0xfe, 0x48, 0x6f, 0x17, 0x62, 0xf3,
    0x6d, 0x48, 0x3f, 0x0e, 0x04, 0xc4, 0xe1, 0xfb, 0x93, 0xc1, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xc5, 0xf8, 0x92, 0xd2, 0x62, 0xf1, 0xfe, 0x48, 0x6f, 0x17, 0x62, 0xf1,
    0xfe, 0x48, 0x6f, 0x1e, 0x62, 0xf3, 0x6d, 0x4a, 0x1e, 0xcb, 0x01, 0x62,
    0xf2, 0xed, 0x48, 0x37, 0xdb, 0xc5, 0xf8, 0x93, 0xc1, 0xc5, 0xf9, 0x93,
    0xcb, 0x01, 0xc8, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x62, 0xe1, 0xfe, 0x28, 0x6f, 0x17, 0x62, 0xb2, 0x6e, 0x20, 0x26, 0xc2,
    0xc5, 0xfb, 0x93, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc5, 0xfe, 0x6f, 0x17,
    0x62, 0xf2, 0x6d, 0x28, 0x27, 0x0e, 0xc5, 0xf9, 0x98, 0xc9, 0x0f, 0x95,
    0xc0, 0x0f, 0xb6, 0xc0, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0xc7, 0xc1, 0xff, 0xff, 0xff, 0xff, 0xc4,
    0xe2, 0xe8, 0xf5, 0xc9, 0xc4, 0xe1, 0xfb, 0x92, 0xc9, 0x62, 0xe1, 0x7f,
    0xc9, 0x6f, 0x06, 0x62, 0xe1, 0x7f, 0x49, 0x7f, 0x07, 0xc3, 0xcc, 0xcc,
    0xc5, 0xfa, 0x6f, 0x12, 0xc4, 0xe2, 0x69, 0x8c, 0x1e, 0xc4, 0xe2, 0x69,
    0x8e, 0x1f, 0xc3, 0xcc, 0xc5, 0xf9, 0x57, 0xc0, 0xc5, 0xfd, 0x58, 0x07,
    0x48, 0x83, 0xc7, 0x20, 0xff, 0xce, 0x75, 0xf4, 0xc4, 0xe3, 0x7d, 0x19,
    0xc1, 0x01, 0xc5, 0xf9, 0x58, 0xc1, 0x85, 0xd2, 0x74, 0x04, 0xc5, 0xfb,
    0x58, 0x01, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc};

const std::vector<std::pair<va_t, std::string>> Functions{
    {Base + 0x0, "add_words"},         {Base + 0x10, "add_first"},
    {Base + 0x30, "between"},          {Base + 0x50, "shifts"},
    {Base + 0x70, "compares"},         {Base + 0x90, "widens"},
    {Base + 0xc0, "same_everywhere"},  {Base + 0xd0, "pair"},
    {Base + 0xf0, "sum_rows"},         {Base + 0x110, "swap_rows"},
    {Base + 0x140, "low_half"},        {Base + 0x160, "put_low"},
    {Base + 0x170, "first_number"},    {Base + 0x190, "takes_vector"},
    {Base + 0x1a0, "wide_loop"},       {Base + 0x1e0, "products"},
    {Base + 0x200, "signed_products"}, {Base + 0x220, "first_product"},
    {Base + 0x240, "equal_bytes"},     {Base + 0x260, "all_equal"},
    {Base + 0x280, "sign_bits"},       {Base + 0x290, "wide_mask"},
    {Base + 0x2b0, "unequal_mask"},    {Base + 0x2d0, "less_masks"},
    {Base + 0x300, "zero_bytes"},      {Base + 0x320, "common_bits"},
    {Base + 0x340, "copy_tail"},       {Base + 0x360, "copy_marked"},
    {Base + 0x370, "sum_doubles"},
};

// Win64 functions, each on a boundary of 16 bytes:
//
//   keeps_sixth: subq $56, %rsp; vmovaps %xmm6, 32(%rsp);
//                vpxor %xmm6, %xmm6, %xmm6; 1: vpaddd (%rcx), %ymm6, %ymm6;
//                addq $32, %rcx; decl %edx; jne 1b; vmovdqu %ymm6, (%r8);
//                vmovaps 32(%rsp), %xmm6; vzeroupper; addq $56, %rsp; ret
//   keeps_half:  subq $56, %rsp; vmovaps %xmm6, 32(%rsp);
//                vpxor %xmm6, %xmm6, %xmm6; 1: vpaddd (%rcx), %xmm6, %xmm6;
//                addq $16, %rcx; decl %edx; jne 1b; vmovdqu %xmm6, (%r8);
//                vmovaps 32(%rsp), %xmm6; addq $56, %rsp; ret
constexpr uint8_t WindowsCode[] = {
    0x48, 0x83, 0xec, 0x38, 0xc5, 0xf8, 0x29, 0x74, 0x24, 0x20, 0xc5, 0xc9,
    0xef, 0xf6, 0xc5, 0xcd, 0xfe, 0x31, 0x48, 0x83, 0xc1, 0x20, 0xff, 0xca,
    0x75, 0xf4, 0xc4, 0xc1, 0x7e, 0x7f, 0x30, 0xc5, 0xf8, 0x28, 0x74, 0x24,
    0x20, 0xc5, 0xf8, 0x77, 0x48, 0x83, 0xc4, 0x38, 0xc3, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x38, 0xc5, 0xf8, 0x29, 0x74, 0x24, 0x20, 0xc5, 0xc9,
    0xef, 0xf6, 0xc5, 0xc9, 0xfe, 0x31, 0x48, 0x83, 0xc1, 0x10, 0xff, 0xca,
    0x75, 0xf4, 0xc4, 0xc1, 0x7a, 0x7f, 0x30, 0xc5, 0xf8, 0x28, 0x74, 0x24,
    0x20, 0x48, 0x83, 0xc4, 0x38, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc};

const std::vector<std::pair<va_t, std::string>> WindowsFunctions{
    {Base + 0x0, "keeps_sixth"},
    {Base + 0x30, "keeps_half"},
};

// System V functions that a number is passed to or that repeat one, each on a
// boundary of 16 bytes:
//
//   add_product: vmovapd %xmm0, %xmm2; testq %rsi, %rsi; je 1f; vmovsd (%rdi),
//                %xmm4; vfmadd132sd (%rsi), %xmm4, %xmm2; vmovsd %xmm2,
//                (%rdi); 1: ret
//   scale_all:   vbroadcastss %xmm0, %ymm2; 1: vmulps (%rdi), %ymm2, %ymm3;
//                vmovups %ymm3, (%rdi); addq $32, %rdi; decl %esi; jne 1b;
//                vzeroupper; ret
//   scale_pair:  vmovddup %xmm0, %xmm2; vmulpd (%rdi), %xmm2, %xmm2; vmovupd
//                %xmm2, (%rdi); ret
//   first_twice: testl %esi, %esi; je 1f; movl %esi, 8(%rdi); 1: movaps %xmm0,
//                %xmm2; shufps $0xe0, %xmm2, %xmm2; movlps %xmm2, (%rdi); ret
//   second_half: movdqu (%rdi), %xmm2; pshufd $0x4e, %xmm2, %xmm2; movq %xmm2,
//                (%rsi); ret
//   add_byte:    vmovd %esi, %xmm2; vpbroadcastb %xmm2, %ymm2; vpaddb (%rdi),
//                %ymm2, %ymm2; vmovdqu %ymm2, (%rdi); vzeroupper; ret
//   add_row:     vbroadcasti128 (%rsi), %ymm2; vpaddd (%rdi), %ymm2, %ymm2;
//                vmovdqu %ymm2, (%rdi); vzeroupper; ret
//   add_rows:    vbroadcasti32x4 (%rsi), %zmm2; vbroadcasti64x4 (%rdx), %zmm3;
//                vpaddd (%rdi), %zmm2, %zmm2; vpaddd %zmm3, %zmm2, %zmm2;
//                vmovdqu64 %zmm2, (%rdi); vzeroupper; ret
//   double_row:  testl %esi, %esi; je 1f; vmovdqu (%rdi), %ymm0; vpaddd %ymm0,
//                %ymm0, %ymm0; vmovdqu %ymm0, (%rdi); 1: vzeroupper; ret
//   sum_pairs:   vxorpd %xmm0, %xmm0, %xmm0; 1: vaddpd (%rdi), %ymm0, %ymm0;
//                addq $32, %rdi; decl %esi; jne 1b; vextractf128 $1, %ymm0,
//                %xmm1; vaddpd %xmm1, %xmm0, %xmm0; vzeroupper; ret
//   sign_of:     vmovaps %xmm0, %xmm2; testl %edi, %edi; je 1f; vandps (%rsi),
//                %xmm2, %xmm3; vmovlps %xmm3, (%rdx); ret; 1: vandps 16(%rsi),
//                %xmm2, %xmm4; vmovlps %xmm4, (%rdx); ret
//   copied_on:   vmovaps %xmm0, %xmm2; testl %edi, %edi; je 1f; vmovaps %xmm2,
//                %xmm5; 2: vxorps (%rsi), %xmm5, %xmm5; addq $16, %rsi; decl
//                %edi; jne 2b; vmovlps %xmm5, (%rdx); 1: vandps (%rdx), %xmm2,
//                %xmm3; vmovlps %xmm3, 8(%rdx); ret
constexpr uint8_t NumberCode[] = {
    0xc5, 0xf9, 0x28, 0xd0, 0x48, 0x85, 0xf6, 0x74, 0x0d, 0xc5, 0xfb, 0x10,
    0x27, 0xc4, 0xe2, 0xd9, 0x99, 0x16, 0xc5, 0xfb, 0x11, 0x17, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc4, 0xe2, 0x7d, 0x18,
    0xd0, 0xc5, 0xec, 0x59, 0x1f, 0xc5, 0xfc, 0x11, 0x1f, 0x48, 0x83, 0xc7,
    0x20, 0xff, 0xce, 0x75, 0xf0, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xc5, 0xfb, 0x12, 0xd0, 0xc5, 0xe9, 0x59, 0x17,
    0xc5, 0xf9, 0x11, 0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0x85, 0xf6, 0x74, 0x03,
    0x89, 0x77, 0x08, 0x0f, 0x28, 0xd0, 0x0f, 0xc6, 0xd2, 0xe0, 0x0f, 0x13,
    0x17, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x6f, 0x17, 0x66, 0x0f, 0x70, 0xd2,
    0x4e, 0x66, 0x0f, 0xd6, 0x16, 0xc3, 0xcc, 0xcc, 0xc5, 0xf9, 0x6e, 0xd6,
    0xc4, 0xe2, 0x7d, 0x78, 0xd2, 0xc5, 0xed, 0xfc, 0x17, 0xc5, 0xfe, 0x7f,
    0x17, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xc4, 0xe2, 0x7d, 0x5a, 0x16, 0xc5, 0xed, 0xfe,
    0x17, 0xc5, 0xfe, 0x7f, 0x17, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x62, 0xf2, 0x7d, 0x48, 0x5a, 0x16, 0x62, 0xf2, 0xfd, 0x48, 0x5b, 0x1a,
    0x62, 0xf1, 0x6d, 0x48, 0xfe, 0x17, 0x62, 0xf1, 0x6d, 0x48, 0xfe, 0xd3,
    0x62, 0xf1, 0xfe, 0x48, 0x7f, 0x17, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x85, 0xf6, 0x74, 0x0c, 0xc5, 0xfe, 0x6f, 0x07, 0xc5, 0xfd, 0xfe, 0xc0,
    0xc5, 0xfe, 0x7f, 0x07, 0xc5, 0xf8, 0x77, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc5, 0xf9, 0x57, 0xc0,
    0xc5, 0xfd, 0x58, 0x07, 0x48, 0x83, 0xc7, 0x20, 0xff, 0xce, 0x75, 0xf4,
    0xc4, 0xe3, 0x7d, 0x19, 0xc1, 0x01, 0xc5, 0xf9, 0x58, 0xc1, 0xc5, 0xf8,
    0x77, 0xc3, 0xcc, 0xcc, 0xc5, 0xf8, 0x28, 0xd0, 0x85, 0xff, 0x74, 0x09,
    0xc5, 0xe8, 0x54, 0x1e, 0xc5, 0xf8, 0x13, 0x1a, 0xc3, 0xc5, 0xe8, 0x54,
    0x66, 0x10, 0xc5, 0xf8, 0x13, 0x22, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xc5, 0xf8, 0x28, 0xd0, 0x85, 0xff, 0x74, 0x14, 0xc5, 0xf8, 0x28, 0xea,
    0xc5, 0xd0, 0x57, 0x2e, 0x48, 0x83, 0xc6, 0x10, 0xff, 0xcf, 0x75, 0xf4,
    0xc5, 0xf8, 0x13, 0x2a, 0xc5, 0xe8, 0x54, 0x1a, 0xc5, 0xf8, 0x13, 0x5a,
    0x08, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc};

const std::vector<std::pair<va_t, std::string>> NumberFunctions{
    {Base + 0x0, "add_product"},  {Base + 0x20, "scale_all"},
    {Base + 0x40, "scale_pair"},  {Base + 0x50, "first_twice"},
    {Base + 0x70, "second_half"}, {Base + 0x80, "add_byte"},
    {Base + 0xa0, "add_row"},     {Base + 0xc0, "add_rows"},
    {Base + 0xf0, "double_row"},  {Base + 0x110, "sum_pairs"},
    {Base + 0x130, "sign_of"},    {Base + 0x150, "copied_on"},
};

template <size_t N>
BinaryImage image(const uint8_t (&Bytes)[N], BinaryFormat Format) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Bytes), std::end(Bytes));
  fasttest::setFormat(Image, Format);
  return Image;
}

std::string text() {
  return fasttest::decompile(image(Code, BinaryFormat::ELF), Functions);
}

std::string numberText() {
  return fasttest::decompile(image(NumberCode, BinaryFormat::ELF),
                             NumberFunctions);
}

std::string windowsText() {
  return fasttest::decompile(image(WindowsCode, BinaryFormat::COFF),
                             WindowsFunctions);
}

} // namespace

TEST(FastX86Elements, NamesAnOperationOnEveryElement) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "add_words"),
            "void add_words(void *rdi, void *rsi)\n"
            "{\n"
            "    *(uint128_t *)rdi = _mm_add_epi16(*(uint128_t *)rdi, "
            "*(uint128_t *)rsi);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "between"),
            "void between(void *rdi, void *rsi, void *rdx)\n"
            "{\n"
            "    *(uint128_t *)rdi = _mm_max_epi16(_mm_min_epu8(*(uint128_t "
            "*)rdi, *(uint128_t *)rsi), *(uint128_t *)rdx);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "shifts"),
            "void shifts(void *rdi)\n"
            "{\n"
            "    *(uint128_t *)rdi = "
            "_mm_srai_epi32(_mm_srli_epi16(_mm_slli_epi32(*(uint128_t *)rdi, "
            "3), 2), 5);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "compares"),
            "void compares(void *rdi, void *rsi)\n"
            "{\n"
            "    uint128_t v1 = *(uint128_t *)rsi;\n"
            "    *(uint128_t *)rdi = _mm_cmpgt_epi32(v1, "
            "_mm_cmpeq_epi8(*(uint128_t *)rdi, v1));\n"
            "}\n");
}

// Interleaved with zeros, the bytes of a half are numbers twice as wide.
TEST(FastX86Elements, NamesOneThatMovesElements) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "widens"),
            "void widens(void *rdi)\n"
            "{\n"
            "    uint128_t v1 = *(uint128_t *)rdi;\n"
            "    *(uint128_t *)rdi = "
            "_mm_shuffle_epi32(_mm_add_epi16(_mm_unpacklo_epi8(v1, 0), "
            "_mm_unpackhi_epi8(v1, 0)), 0x1b);\n"
            "}\n");
}

// The sum of the other elements is never read, and two of them are written
// shorter one by one than put together and named.
TEST(FastX86Elements, DoesTheElementsReadAlone) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "add_first"),
            "uint32_t add_first(void *rdi, void *rsi)\n"
            "{\n"
            "    return (uint32_t)*(uint128_t *)rdi + (uint32_t)*(uint128_t "
            "*)rsi;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "pair"),
            "void pair(void *rdi, void *rsi)\n"
            "{\n"
            "    uint64_t v1 = *(uint64_t *)rdi;\n"
            "    uint64_t v2 = *(uint64_t *)rsi;\n"
            "    *(uint64_t *)rdi = (uint64_t)((uint32_t)(v1 >> 32) - "
            "(uint32_t)(v2 >> 32)) << 32 | (uint32_t)v1 - (uint32_t)v2;\n"
            "}\n");
}

// The product of the low halves of the elements, or of the one pair read.
TEST(FastX86Elements, NamesAProductTwiceAsWide) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "products"),
            "void products(void *rdi, void *rsi)\n"
            "{\n"
            "    *(uint128_t *)rdi = _mm_mul_epu32(*(uint128_t *)rdi, "
            "*(uint128_t *)rsi);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "signed_products"),
            "void signed_products(void *rdi, void *rsi)\n"
            "{\n"
            "    *(uint256_t *)rdi = _mm256_mul_epi32(*(uint256_t *)rdi, "
            "*(uint256_t *)rsi);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "first_product"),
            "uint64_t first_product(void *rdi, void *rsi)\n"
            "{\n"
            "    return (uint64_t)(uint32_t)*(uint128_t *)rdi * "
            "(uint32_t)*(uint128_t *)rsi;\n"
            "}\n");
}

// The highest bit of every element, put together to a number.
TEST(FastX86Elements, NamesTheMaskOfTheElements) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "equal_bytes"),
            "uint32_t equal_bytes(void *rdi, void *rsi)\n"
            "{\n"
            "    return (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(*(uint128_t "
            "*)rdi, *(uint128_t *)rsi));\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "all_equal"),
            "uint32_t all_equal(void *rdi, void *rsi)\n"
            "{\n"
            "    return "
            "(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(*(uint256_t "
            "*)rdi, *(uint256_t *)rsi)) == 0xffffffff;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "sign_bits"),
            "uint32_t sign_bits(void *rdi)\n"
            "{\n"
            "    uint128_t v1 = *(uint128_t *)rdi;\n"
            "    return (uint32_t)_mm_movemask_ps(v1) | "
            "(uint32_t)_mm_movemask_pd(v1) << 4;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "wide_mask"),
            "uint64_t wide_mask(void *rdi)\n"
            "{\n"
            "    return (uint64_t)_mm512_movepi8_mask(*(uint512_t *)rdi);\n"
            "}\n");
}

// A mask an instruction makes with a bit for each element: of a comparison,
// and of whether two have a bit in common.
TEST(FastX86Elements, NamesTheMaskOfAComparison) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "unequal_mask"),
            "uint64_t unequal_mask(void *rdi, void *rsi)\n"
            "{\n"
            "    return _mm512_cmpneq_epi8_mask(*(uint512_t *)rdi, *(uint512_t "
            "*)rsi);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "less_masks"),
            "uint32_t less_masks(void *rdi, void *rsi, uint16_t rdx)\n"
            "{\n"
            "    uint512_t v1 = *(uint512_t *)rdi;\n"
            "    uint512_t v2 = *(uint512_t *)rsi;\n"
            "    return (_mm512_cmplt_epu32_mask(v1, v2) & rdx) + "
            "_mm512_cmplt_epi64_mask(v2, v1);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "zero_bytes"),
            "uint32_t zero_bytes(void *rdi)\n"
            "{\n"
            "    uint256_t v1 = *(uint256_t *)rdi;\n"
            "    return _mm256_testn_epi8_mask(v1, v1);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "common_bits"),
            "uint32_t common_bits(void *rdi, void *rsi)\n"
            "{\n"
            "    return _mm256_test_epi32_mask(*(uint256_t *)rdi, *(uint256_t "
            "*)rsi) != 0;\n"
            "}\n");
}

// An access to memory under a mask takes the mask as the code has it: a bit
// for each element, or the highest bits of a vector's.
TEST(FastX86Elements, NamesAnAccessUnderAMask) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "copy_tail"),
            "void copy_tail(uint64_t rdi, uint64_t rsi, uint64_t rdx)\n"
            "{\n"
            "    uint64_t v1 = rdx & 0xff;\n"
            "    uint64_t v2 = v1 < 0x40 ? (v1 < 64 ? (uint64_t)1 << v1 : 0) - "
            "1 : 0xffffffffffffffff;\n"
            "    uint512_t v3 = _mm512_maskz_loadu_epi8(v2, rsi);\n"
            "    _mm512_mask_storeu_epi8(rdi, v2, _mm512_maskz_mov_epi8(v2, "
            "v3));\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "copy_marked"),
            "void copy_marked(uint64_t rdi, uint64_t rsi, void *rdx)\n"
            "{\n"
            "    uint128_t v1 = *(uint128_t *)rdx;\n"
            "    uint128_t v2 = _mm_maskload_epi32(rsi, v1);\n"
            "    _mm_maskstore_epi32(rdi, v1, v2);\n"
            "}\n");
}

TEST(FastX86Elements, ComputesWhatEveryElementIsKnownToHold) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "same_everywhere"),
            "void same_everywhere(void *rdi)\n"
            "{\n"
            "    *(uint128_t *)rdi = _mm_set1_epi32(1);\n"
            "}\n");
}

// Its cells of eight bytes are never written apart. VZEROUPPER leaves the
// low half of every register as it is: it neither passes one on nor returns
// one.
TEST(FastX86Elements, KeepsARegisterWrittenWholeInOneVariable) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "sum_rows"),
            "void sum_rows(void *rdi, uint32_t rsi, void *rdx)\n"
            "{\n"
            "    uint256_t ymm2;\n"
            "    ymm2 = 0;\n"
            "    while (1) {\n"
            "        uint8_t v1 = rsi != 1;\n"
            "        rsi = rsi - 1;\n"
            "        ymm2 = _mm256_add_epi32(ymm2, *(uint256_t *)rdi);\n"
            "        rdi = rdi + 0x20;\n"
            "        if (!v1) break;\n"
            "    }\n"
            "    *(uint256_t *)rdx = ymm2;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "swap_rows"),
            "void swap_rows(void *rdi, void *rsi, uint32_t rdx)\n"
            "{\n"
            "    uint256_t ymm2, ymm3;\n"
            "    ymm2 = *(uint256_t *)rdi;\n"
            "    ymm3 = *(uint256_t *)rsi;\n"
            "    if (rdx != 0) {\n"
            "        uint256_t v1 = ymm3;\n"
            "        uint256_t v2 = ymm2;\n"
            "        ymm2 = v1;\n"
            "        ymm3 = v2;\n"
            "    }\n"
            "    *(uint256_t *)rdi = ymm2;\n"
            "    *(uint256_t *)rsi = ymm3;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "wide_loop"),
            "void wide_loop(void *rdi, void *rsi, uint32_t rdx)\n"
            "{\n"
            "    uint512_t zmm2, zmm3;\n"
            "    zmm2 = 0;\n"
            "    zmm3 = *(uint512_t *)rsi;\n"
            "    while (1) {\n"
            "        uint8_t v1 = rdx != 1;\n"
            "        rdx = rdx - 1;\n"
            "        zmm2 = _mm512_sub_epi32(zmm2, *(uint512_t *)rdi) ^ zmm3;\n"
            "        rdi = rdi + 0x40;\n"
            "        if (!v1) break;\n"
            "    }\n"
            "    *(uint256_t *)rsi = _mm256_add_epi32((uint256_t)zmm2, "
            "(uint256_t)(zmm2 >> 256));\n"
            "}\n");
}

// A load of the low half with VEX clears the bytes above what it leaves, which
// reads none of them: the variable is as wide as what is read.
TEST(FastX86Elements, ReadsAPartOfARegisterKeptWhole) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "low_half"),
            "void low_half(void *rdi, void *rsi, uint32_t rdx)\n"
            "{\n"
            "    uint128_t xmm2;\n"
            "    xmm2 = (uint128_t)*(uint256_t *)rdi;\n"
            "    if (rdx != 0) {\n"
            "        xmm2 = (uint128_t)(uint64_t)(xmm2 >> 64) << 64 | "
            "*(uint64_t *)rsi;\n"
            "    }\n"
            "    *(uint128_t *)rdi = xmm2;\n"
            "}\n");
}

// One that computes with a single number gives the bytes above it as its first
// operand has them: that is no use of the whole register, and nothing was
// passed there.
TEST(FastX86Elements, KeepsTheCellsOfARegisterReadForANumber) {
  EXPECT_EQ(functionText(numberText(), "add_product"),
            "void add_product(double *rdi, double *rsi, double xmm0_0)\n"
            "{\n"
            "    double xmm2_0;\n"
            "    xmm2_0 = xmm0_0;\n"
            "    if (rsi != 0) {\n"
            "        *rdi = __builtin_fma(xmm2_0, *rsi, *rdi);\n"
            "    }\n"
            "}\n");
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "first_number"),
            "void first_number(void *rdi, void *rsi, uint32_t rdx, float "
            "*rcx)\n"
            "{\n"
            "    uint64_t xmm2_0;\n"
            "    xmm2_0 = (uint64_t)*(uint128_t *)rdi;\n"
            "    if (rdx != 0) {\n"
            "        xmm2_0 = (uint64_t)*(uint128_t *)rsi;\n"
            "    }\n"
            "    *(float *)rdi = __builtin_bit_cast(float, (uint32_t)xmm2_0) + "
            "*rcx;\n"
            "}\n");
  // Two of the four sums are all that is read in the end.
  EXPECT_EQ(
      functionText(Text, "sum_doubles"),
      "double sum_doubles(void *rdi, uint32_t rsi, uint32_t rdx, double "
      "*rcx)\n"
      "{\n"
      "    double xmm0_0;\n"
      "    double xmm0_2;\n"
      "    xmm0_0 = 0.0;\n"
      "    xmm0_2 = 0.0;\n"
      "    while (1) {\n"
      "        uint256_t v1 = *(uint256_t *)rdi;\n"
      "        uint8_t v2 = rsi != 1;\n"
      "        rsi = rsi - 1;\n"
      "        xmm0_0 = xmm0_0 + __builtin_bit_cast(double, "
      "(uint64_t)v1);\n"
      "        xmm0_2 = xmm0_2 + __builtin_bit_cast(double, (uint64_t)(v1 "
      ">> 128));\n"
      "        rdi = rdi + 0x20;\n"
      "        if (!v2) break;\n"
      "    }\n"
      "    xmm0_0 = xmm0_0 + xmm0_2;\n"
      "    if (rdx != 0) {\n"
      "        return xmm0_0 + *rcx;\n"
      "    }\n"
      "    return xmm0_0;\n"
      "}\n");
}

TEST(FastX86Elements, NamesAValueInEveryElement) {
  const std::string Text = numberText();
  EXPECT_EQ(functionText(Text, "scale_all"),
            "void scale_all(void *rdi, uint32_t rsi, uint64_t xmm0_0)\n"
            "{\n"
            "    uint256_t ymm2;\n"
            "    ymm2 = _mm256_set1_epi32((uint32_t)xmm0_0);\n"
            "    while (1) {\n"
            "        *(uint256_t *)rdi = _mm256_mul_ps(ymm2, *(uint256_t "
            "*)rdi);\n"
            "        uint8_t v1 = rsi != 1;\n"
            "        rsi = rsi - 1;\n"
            "        rdi = rdi + 0x20;\n"
            "        if (!v1) break;\n"
            "    }\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "scale_pair"),
            "void scale_pair(void *rdi, double xmm0_0)\n"
            "{\n"
            "    *(uint128_t *)rdi = _mm_mul_pd(_mm_set1_pd(xmm0_0), "
            "*(uint128_t *)rdi);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "add_byte"),
            "void add_byte(void *rdi, uint8_t rsi)\n"
            "{\n"
            "    *(uint256_t *)rdi = _mm256_add_epi8(_mm256_set1_epi8(rsi), "
            "*(uint256_t *)rdi);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "add_row"),
            "void add_row(void *rdi, void *rsi)\n"
            "{\n"
            "    *(uint256_t *)rdi = "
            "_mm256_add_epi32(_mm256_broadcastsi128_si256(*(uint128_t *)rsi), "
            "*(uint256_t *)rdi);\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "add_rows"),
            "void add_rows(void *rdi, void *rsi, void *rdx)\n"
            "{\n"
            "    *(uint512_t *)rdi = _mm512_add_epi32(_mm512_add_epi32("
            "_mm512_broadcast_i32x4(*(uint128_t *)rsi), *(uint512_t *)rdi), "
            "_mm512_broadcast_i64x4(*(uint256_t *)rdx));\n"
            "}\n");
}

// Eight bytes that lie beside each other in the operand, or are one element of
// it twice, need no operation: nor is what else the operand holds read then,
// which a register that carries a number was not given.
TEST(FastX86Elements, ReadsAHalfOfWhatIsMovedWhereItWas) {
  const std::string Text = numberText();
  EXPECT_EQ(functionText(Text, "first_twice"),
            "void first_twice(void *rdi, uint32_t rsi, uint64_t xmm0_0)\n"
            "{\n"
            "    if (rsi != 0) {\n"
            "        *(uint32_t *)(rdi + 8) = rsi;\n"
            "    }\n"
            "    *(uint64_t *)rdi = (uint64_t)(uint32_t)xmm0_0 << 32 | "
            "(uint32_t)xmm0_0;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "second_half"),
            "void second_half(void *rdi, void *rsi)\n"
            "{\n"
            "    *(uint64_t *)rsi = (uint64_t)(*(uint128_t *)rdi >> 64);\n"
            "}\n");
}

// The heading has it as every caller does, by its first eight bytes.
TEST(FastX86Elements, TakesTheFirstPartOfARegisterKeptWhole) {
  EXPECT_EQ(functionText(numberText(), "double_row"),
            "uint64_t double_row(void *rdi, uint32_t rsi, uint64_t xmm0_0)\n"
            "{\n"
            "    uint256_t ymm0 = xmm0_0;\n"
            "    if (rsi != 0) {\n"
            "        uint256_t v1 = *(uint256_t *)rdi;\n"
            "        uint256_t v2 = _mm256_add_epi32(v1, v1);\n"
            "        *(uint256_t *)rdi = v2;\n"
            "        ymm0 = v2;\n"
            "    }\n"
            "    return (uint64_t)ymm0;\n"
            "}\n");
}

// The number in its low bytes is a floating one where that is all the function
// leaves there.
TEST(FastX86Elements, ReturnsTheNumberInARegisterKeptWhole) {
  EXPECT_EQ(functionText(numberText(), "sum_pairs"),
            "double sum_pairs(void *rdi, uint32_t rsi)\n"
            "{\n"
            "    uint256_t ymm0;\n"
            "    ymm0 = 0;\n"
            "    while (1) {\n"
            "        uint8_t v1 = rsi != 1;\n"
            "        rsi = rsi - 1;\n"
            "        ymm0 = _mm256_add_pd(ymm0, *(uint256_t *)rdi);\n"
            "        rdi = rdi + 0x20;\n"
            "        if (!v1) break;\n"
            "    }\n"
            "    return __builtin_bit_cast(double, (uint64_t)ymm0) + "
            "__builtin_bit_cast(double, (uint64_t)(ymm0 >> 128));\n"
            "}\n");
}

TEST(FastX86Elements, KeepsTheCellsOfARegisterWrittenInParts) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "put_low"),
            "void put_low(void *rdi, void *rsi, uint32_t rdx)\n"
            "{\n"
            "    uint64_t xmm2_0, xmm2_1;\n"
            "    uint128_t v1 = *(uint128_t *)rdi;\n"
            "    xmm2_0 = (uint64_t)v1;\n"
            "    xmm2_1 = (uint64_t)(v1 >> 64);\n"
            "    if (rdx != 0) {\n"
            "        xmm2_0 = *(uint64_t *)rsi;\n"
            "    }\n"
            "    *(uint128_t *)rdi = (uint128_t)xmm2_1 << 64 | xmm2_0;\n"
            "}\n");
}

// What a caller passes in it is a number of eight bytes, as every function
// that calls this one has it.
TEST(FastX86Elements, KeepsTheCellsOfARegisterPassedToTheFunction) {
  const std::string Text = text();
  EXPECT_EQ(functionText(Text, "takes_vector"),
            "void takes_vector(uint32_t rdi, void *rsi, uint64_t xmm0_0, "
            "uint64_t xmm1_0, uint64_t xmm2_0)\n"
            "{\n"
            "    uint64_t xmm2_1;\n"
            "    if (rdi != 0) {\n"
            "        uint128_t v1 = (uint128_t)xmm2_1 << 64 | xmm2_0;\n"
            "        uint128_t v2 = _mm_add_epi32(v1, v1);\n"
            "        uint64_t v3 = (uint64_t)v2;\n"
            "        uint64_t v4 = (uint64_t)(v2 >> 64);\n"
            "        xmm2_0 = v3;\n"
            "        xmm2_1 = v4;\n"
            "    }\n"
            "    *(uint128_t *)rsi = (uint128_t)xmm2_1 << 64 | xmm2_0;\n"
            "}\n");
}

// Win64 has a function give back the low 16 bytes of xmm6 as it found them.
TEST(FastX86Elements, KeepsNoMoreOfAPreservedRegisterThanItsCallerHas) {
  const std::string Text = windowsText();
  const std::string Whole = functionText(Text, "keeps_half");
  EXPECT_EQ(Whole, "void keeps_half(void *rcx, uint32_t rdx, void *r8)\n"
                   "{\n"
                   "    uint128_t xmm6;\n"
                   "    xmm6 = 0;\n"
                   "    while (1) {\n"
                   "        uint8_t v1 = rdx != 1;\n"
                   "        rdx = rdx - 1;\n"
                   "        xmm6 = _mm_add_epi32(xmm6, *(uint128_t *)rcx);\n"
                   "        rcx = rcx + 0x10;\n"
                   "        if (!v1) break;\n"
                   "    }\n"
                   "    *(uint128_t *)r8 = xmm6;\n"
                   "}\n");
  const std::string Parts = functionText(Text, "keeps_sixth");
  EXPECT_EQ(
      Parts.rfind("void keeps_sixth(void *rcx, uint32_t rdx, void *r8)", 0), 0u)
      << Parts;
  EXPECT_NE(Parts.find("uint64_t xmm6_0, xmm6_1, xmm6_2, xmm6_3;"),
            std::string::npos)
      << Parts;
  EXPECT_EQ(Parts.find("xmm0_"), std::string::npos) << Parts;
}

// A register that is given whole what one passed has holds nothing more of
// what the caller put there than that one's first eight bytes, by whatever
// number of copies it comes.
TEST(FastX86Elements, KeepsTheCellsOfACopiedArgument) {
  const std::string Text = numberText();
  EXPECT_EQ(functionText(Text, "sign_of"),
            "void sign_of(uint32_t rdi, void *rsi, void *rdx, uint64_t "
            "xmm0_0)\n"
            "{\n"
            "    uint64_t xmm2_0;\n"
            "    xmm2_0 = xmm0_0;\n"
            "    if (rdi == 0) {\n"
            "        *(uint64_t *)rdx = xmm2_0 & (uint64_t)*(uint128_t *)(rsi "
            "+ 0x10);\n"
            "        return;\n"
            "    }\n"
            "    *(uint64_t *)rdx = xmm2_0 & (uint64_t)*(uint128_t *)rsi;\n"
            "}\n");
  EXPECT_EQ(functionText(Text, "copied_on"),
            "void copied_on(uint32_t rdi, void *rsi, void *rdx, uint64_t "
            "xmm0_0)\n"
            "{\n"
            "    uint64_t xmm2_0, xmm5_0;\n"
            "    xmm2_0 = xmm0_0;\n"
            "    if (rdi != 0) {\n"
            "        xmm5_0 = xmm2_0;\n"
            "        while (1) {\n"
            "            uint8_t v1 = rdi != 1;\n"
            "            rdi = rdi - 1;\n"
            "            xmm5_0 = xmm5_0 ^ (uint64_t)*(uint128_t *)rsi;\n"
            "            rsi = rsi + 0x10;\n"
            "            if (!v1) break;\n"
            "        }\n"
            "        *(uint64_t *)rdx = xmm5_0;\n"
            "    }\n"
            "    *(uint64_t *)(rdx + 8) = xmm2_0 & (uint64_t)*(uint128_t "
            "*)rdx;\n"
            "}\n");
}

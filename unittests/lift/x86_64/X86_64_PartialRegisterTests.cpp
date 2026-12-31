//===- X86_64_PartialRegisterTests.cpp - Writes of part of a register -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A write of AL, AH or AX, or of an XMM register by a legacy instruction,
// keeps the rest of the register, which later code reads as one.  Each kernel
// spells its instructions; the C of both routes runs on the host beside them.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

class X86_64_PartialRegister : public HighCHostExecutionTest {
protected:
  /// Run the C of \p Functions, which FUNCTION defines, beside their machine
  /// code: each of \p Names with some numbers and four words of memory.
  void expectRunsAsWritten(const std::string &Functions,
                           std::initializer_list<const char *> Names,
                           bool WithLLVMC = true) {
    std::string Kernel = R"C(
typedef unsigned long long u64;
#define FUNCTION(Name, Text)                                                   \
  __attribute__((naked, noinline, sysv_abi)) u64 Name(u64 *M, u64 A, u64 B,    \
                                                      u64 C) {                 \
    __asm__(".intel_syntax noprefix\n" Text "\nret\n.att_syntax");             \
  }
)C" + Functions + R"C(
int entry(int Seed) {
  u64 Hash = 0;
  for (int Round = 1; Round != 9; ++Round) {
    u64 A = (u64)(Seed + Round) * 0x9E3779B97F4A7C15ull, B = A >> 9 ^ A << 23;
)C";
    for (const char *Name : Names)
      if (llvm::StringRef(Name) != "entry")
        Kernel += std::string("    {\n      u64 M[4] = {A ^ B, A + 5, B, 7};\n"
                              "      Hash = Hash * 1000003 + ") +
                  Name +
                  "(M, A, B, Round);\n"
                  "      Hash = Hash * 31 + M[0] + M[1] * 3 + M[2] * 5 + "
                  "M[3] * 7;\n    }\n";
    Kernel += "  }\n  return (int)(Hash ^ Hash >> 32);\n}\n";
    for (const bool Llvm : {false, true}) {
      if (Llvm && !WithLLVMC)
        continue;
      SCOPED_TRACE(Llvm ? "llvm" : "highc");
      LLVMC = Llvm;
      expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, Kernel,
                                "entry", Names, {0, 1, -7, 4711});
    }
  }
};

// The bytes beside the written one are the parameter's. A mask or a test takes
// them, too.
TEST_F(X86_64_PartialRegister, AMaskTakesTheBytesBesideTheWrittenOne) {
  expectRunsAsWritten(R"C(
FUNCTION(added, "add sil, dl; and esi, edx; mov eax, esi")
FUNCTION(moved, "mov sil, dl; and rsi, rdx; mov rax, rsi")
FUNCTION(sign, "mov si, dx; xor eax, eax; test esi, esi; js 1f; inc eax; 1:")
FUNCTION(bits, "mov sil, 1; xor eax, eax; test edx, esi; setne al")
FUNCTION(cleared, "xor sil, sil; mov eax, esi; test esi, esi; jne 1f;"
                  "mov eax, 5; 1:")
)C",
                      {"entry", "added", "moved", "sign", "bits", "cleared"});
}

// DH is the second byte of what the caller passed in RDX.
TEST_F(X86_64_PartialRegister, TheSecondByteOfAParameterIsItsOwn) {
  expectRunsAsWritten(R"C(
FUNCTION(second, "movzx eax, dh")
FUNCTION(both, "movzx eax, dh; movzx ecx, ch; lea eax, [rax + rcx*2]")
FUNCTION(compared, "xor eax, eax; cmp dh, 18; setg al")
FUNCTION(replaced, "mov dh, cl; mov rax, rdx")
)C",
                      {"entry", "second", "both", "compared", "replaced"});
}

// The next round of a loop, and the code after it, read the whole register.
TEST_F(X86_64_PartialRegister, AWholeReadFollowsAPartialWriteOfAnotherBlock) {
  expectRunsAsWritten(
      R"C(
FUNCTION(after, "mov rax, rsi; 1: add dl, 77; dec ecx; jnz 1b; xor rax, rdx")
FUNCTION(looped, "1: add [rdi + 8], rsi; sub si, dx; dec ecx; jnz 1b;"
                 "mov eax, esi")
FUNCTION(body, "xor eax, eax; 1: dec ecx; js 2f; add [rdi + 8], rsi;"
               "add sil, dl; jmp 1b; 2:")
FUNCTION(nested, "xor eax, eax; 1: mov r8d, 3; 2: cmp rsi, rdx; adc rax, r8;"
                 "sub si, r8w; dec r8d; jnz 2b; ror rdx, 3; dec ecx; jnz 1b")
FUNCTION(halves, "1: add dh, cl; test cl, 1; je 2f; mov dl, dh;"
                 "2: dec ecx; jnz 1b; lea rax, [rdx + rsi]")
FUNCTION(arm, "test sil, 1; je 1f; mov dl, 9; 1: test sil, 2; je 2f;"
              "mov dx, cx; 2: mov rax, rdx")
FUNCTION(shifted, "xor eax, eax; 1: mov r8d, esi; and r8b, 1; add al, r8b;"
                  "shr sil, 1; jne 1b")
FUNCTION(called, "push rbx; mov ebx, 3; 1: mov bl, sil; lea rax, [rbx + rdx];"
                 "add rsi, rbx; dec ecx; jnz 1b; pop rbx")
)C",
      {"entry", "after", "looped", "body", "nested", "halves", "arm", "shifted",
       "called"});
}

// A view between the written byte and the whole register, read after the
// write in the write's own block.
TEST_F(X86_64_PartialRegister, AViewBetweenTheByteAndTheRegister) {
  expectRunsAsWritten(R"C(
FUNCTION(between, "add dl, sil; cmp edx, ecx; setg cl; movzx eax, cl;"
                  "test eax, eax; je 1f; add rax, rdx; 1:")
FUNCTION(summed, "xor eax, eax; 1: add dl, sil; add eax, edx; dec ecx;"
                 "jnz 1b; add rax, rdx")
)C",
                      {"entry", "between", "summed"});
}

// A legacy instruction keeps the upper half of the YMM register.
TEST_F(X86_64_PartialRegister, ALegacyVectorWriteKeepsTheUpperHalf) {
#if defined(__x86_64__) && defined(__GNUC__)
  if (!__builtin_cpu_supports("avx"))
    GTEST_SKIP() << "the kernel needs AVX";
#endif
  expectRunsAsWritten(R"C(
FUNCTION(looped, "vmovups ymm1, [rdi]; movups xmm2, [rdi + 8];"
                 "1: paddq xmm1, xmm2; dec ecx; jnz 1b;"
                 "vmovups [rdi], ymm1; vzeroupper; xor eax, eax")
FUNCTION(arm, "vmovups ymm1, [rdi]; movups xmm2, [rdi + 8]; test sil, 1;"
              "je 1f; pxor xmm1, xmm2;"
              "1: vmovups [rdi], ymm1; vzeroupper; xor eax, eax")
)C",
                      {"entry", "looped", "arm"});
}

// The result is all of RAX, however little of it the last block writes.
TEST_F(X86_64_PartialRegister, AReturnKeepsTheBytesBesideItsLastWrite) {
  expectRunsAsWritten(R"C(
FUNCTION(joined, "mov rax, rsi; test cl, 1; je 1f; add rax, rdx;"
                 "1: mov al, 82")
FUNCTION(halved, "mov rax, rsi; test cl, 1; je 1f; mov ax, dx; 1: xor al, 9")
FUNCTION(looped, "mov rax, rsi; 1: add al, 24; dec ecx; jnz 1b; mov ax, dx")
)C",
                      {"entry", "joined", "halved", "looped"});
}

// A caller reads all of RDX beside RAX: a partial write of it keeps the rest
// up to the return.
TEST_F(X86_64_PartialRegister, AReturnHandsTheWholeSecondRegisterBack) {
  // The LLVM route's C returns the first register of such a pair only.
  expectRunsAsWritten(
      R"C(
#define PAIR(Name, Text)                                                       \
  FUNCTION(pair_##Name, Text)                                                  \
  FUNCTION(Name, "push rbx; call pair_" #Name ";"                              \
                 "ror rax, 7; xor rax, rdx; pop rbx")
PAIR(looped, "mov rax, rsi; mov rdx, [rdi]; 1: add dl, al; dec ecx; jnz 1b")
PAIR(arm, "mov rax, rsi; mov rdx, [rdi]; test cl, 1; je 1f; mov dl, 7; 1:")
PAIR(second, "mov rax, rsi; mov rdx, [rdi];"
             "1: add dh, cl; xor al, dh; dec ecx; jnz 1b")
)C",
      {"entry", "looped", "arm", "second"}, /*WithLLVMC=*/false);
}

// Nothing says how much of a register the target of a pointer reads: it gets
// what the register holds, the bytes beside the written one among them.
TEST_F(X86_64_PartialRegister, AnUnknownCalleeGetsTheWholeRegister) {
  expectRunsAsWritten(
      R"C(
static __attribute__((noinline)) u64 mixed(u64 A, u64 B) { return A * 3 ^ B; }
__attribute__((used)) static u64 (*Target)(u64, u64) = mixed;
FUNCTION(looped, "push rbx; mov rax, rdi; mov rdi, [rax];"
                 "1: add dil, [rax]; dec ecx; jnz 1b;"
                 "call [rip + Target]; pop rbx")
FUNCTION(arm, "push rbx; mov rdi, [rdi]; test cl, 1; je 1f; mov dil, 5;"
              "1: call [rip + Target]; pop rbx")
FUNCTION(second, "push rbx; mov rdi, rdx; test cl, 1; je 1f; mov si, dx;"
                 "1: call [rip + Target]; pop rbx")
)C",
      {"entry", "looped", "arm", "second"});
}

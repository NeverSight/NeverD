//===- JumpTableJoinedGuardTests.cpp - Joined range guards ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Checks entry and backedge guards through native decoding and both C routes.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/ir/med/AArch64/AArch64ReturnProtection.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/Support/Program.h"

#include <set>

namespace {

class JumpTableJoinedGuard : public NeverDLiftTest {
protected:
  void SetUp() override {
    NeverDLiftTest::SetUp();
    if (!hasCrossTargetClang())
      GTEST_SKIP() << "cross-target Clang is unavailable";
  }

  fs::path fixture(const std::string &Format, unsigned Variant) {
    const bool COFF = Format == "coff", MachO = Format == "macho";
    const fs::path Source = tmpFile(Format + std::to_string(Variant) + ".s");
    const fs::path Object = tmpFile(Format + std::to_string(Variant) + ".o");
    std::ofstream Out(Source);
    Out << (MachO ? ".section __TEXT,__text,regular,pure_instructions\n"
                  : ".text\n")
        << ".globl jt_joined_guard\n";
    if (COFF)
      Out << ".def jt_joined_guard; .scl 2; .type 32; .endef\n";
    else if (!MachO)
      Out << ".type jt_joined_guard,@function\n";
    Out << "jt_joined_guard:\n  lea .Ltable(%rip),%r8\n  mov "
        << (COFF ? (Variant == 5 ? "%rcx" : "%ecx")
                 : (Variant == 5 ? "%rdi" : "%edi"))
        << (Variant == 5 ? ",%r10\n" : ",%r10d\n");
    auto Guard = [&] {
      Out << (Variant == 7 ? "  cmp $3,%r10d\n  jae .Lexit\n"
                           : "  cmp $2,%r10d\n  ja .Lexit\n");
    };
    if (Variant != 1)
      Guard();
    Out << ".Ldispatch:\n";
    if (Variant == 1)
      Guard();
    if (Variant == 3)
      Out << "  mov $255,%r10b\n";
    Out << "  movslq (%r8,%r10,4),%rax\n"
           "  add %r8,%rax\n  jmp *%rax\n.Lzero:\n  mov "
        << (COFF ? (Variant == 5 ? "%rdx" : "%edx")
                 : (Variant == 5 ? "%rsi" : "%esi"))
        << (Variant == 5 ? ",%r10\n" : ",%r10d\n");
    if (Variant == 1 || Variant == 2)
      Out << "  jmp .Ldispatch\n";
    else {
      Out << "  cmp $"
          << (Variant == 6   ? 5
              : Variant == 7 ? 3
                             : 2)
          << ",%r10d\n";
      // INC preserves CF but changes ZF. Those flags no longer describe one
      // index comparison; the equality arm can admit an out-of-range value.
      if (Variant == 4)
        Out << "  inc %r9d\n";
      Out << (Variant == 7 ? "  jb .Ldispatch\n" : "  jbe .Ldispatch\n");
    }
    Out << ".Lexit:\n  mov $99,%eax\n  ret\n"
           ".Lone:\n  mov $1,%eax\n  ret\n"
           ".Ltwo:\n  mov $2,%eax\n  ret\n";
    if (!COFF && !MachO)
      Out << ".size jt_joined_guard,.-jt_joined_guard\n";
    Out << (MachO  ? ".section __TEXT,__const\n"
            : COFF ? ".section .rdata,\"dr\"\n"
                   : ".section .rodata\n")
        << ".p2align 2\n.Ltable:\n"
           "  .long .Lzero-.Ltable\n  .long .Lone-.Ltable\n"
           "  .long .Ltwo-.Ltable\n  .long .Lexit-.Ltable\n";
    if (!COFF && !MachO)
      Out << ".section .note.GNU-stack,\"\",@progbits\n";
    Out.close();
    const std::string Triple = COFF    ? "x86_64-pc-windows-msvc"
                               : MachO ? "x86_64-apple-darwin"
                                       : "x86_64-unknown-linux-gnu";
    const auto Built =
        exec(NEVERD_TEST_CLANG,
             {"-target", Triple, "-c", Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    return Object;
  }

  fs::path readonlyFixture(unsigned Variant) {
    const fs::path Source =
        tmpFile("readonly" + std::to_string(Variant) + ".s");
    const fs::path Object =
        tmpFile("readonly" + std::to_string(Variant) + ".o");
    const fs::path Binary = tmpFile("readonly" + std::to_string(Variant));
    std::ofstream Out(Source);
    Out << ".text\n.globl jt_joined_guard\n.type jt_joined_guard,@function\n"
           "jt_joined_guard:\n  paciasp\n  mov x9,#0\n  mov x11,#7\n"
           "  adr x10,records\n  b search\n"
           "greater:\n  add x9,x12,#1\n  mov x12,x11\n"
           "smaller:\n  mov x11,x12\n  cmp x12,x9\n  b.eq found\n"
           "search:\n  add x12,x9,x11\n  lsr x12,x12,#1\n"
           "  add x13,x10,x12,lsl#1\n  ldrb w14,[x13]\n"
           "  cmp w0,w14\n  b.hi greater\n  b smaller\n"
           "found:\n  add x13,x10,x9,lsl#1\n  ldrb w8,[x13,#1]\n";
    if (Variant == 2)
      Out << "  mov w8,w1\n";
    Out << "  adr x9,table\n  adr x10,zero\n"
           "  ldrb w11,[x9,x8]\n  add x10,x10,x11,lsl#2\n  br x10\n"
           "zero:\n  mov w0,#0\n  b done\n"
           "one:\n  mov w0,#1\n  b done\n"
           "two:\n  mov w0,#2\n"
           "done:\n  autiasp\n  ret\n"
           ".size jt_joined_guard,.-jt_joined_guard\n"
           ".section .rodata,\"a\",@progbits\ntable:\n"
           "  .byte (zero-zero)/4,(one-zero)/4,(two-zero)/4\n"
           "  .byte (done-zero)/4\n";
    Out << (Variant == 1 ? ".section .data,\"aw\",@progbits\n"
                         : ".section .rodata,\"a\",@progbits\n");
    Out << "records:\n  .byte 10,0,20,1,30,2,40,0,50,1,60,2,70,0,80,"
        << (Variant == 3 ? 255 : 1) << "\n";
    Out.close();
    const auto Assembled =
        exec(NEVERD_TEST_CLANG, {"-target", "aarch64-linux-gnu", "-c",
                                 Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Assembled.ok()) << Assembled.err;
    const auto Linked =
        exec("ld.lld",
             {"-e", "jt_joined_guard", Object.string(), "-o", Binary.string()});
    EXPECT_TRUE(Linked.ok()) << Linked.err;
    return Binary;
  }

  static neverd::LowFunc build(const neverd::BinaryImage &Image,
                               neverd::CFGBuilder &Builder,
                               const char *Name = "jt_joined_guard") {
    const auto *Function = Image.findSymbol(Name);
    EXPECT_NE(Function, nullptr);
    if (!Function)
      return {};
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    return Builder.build(Image, Decoder, Function->Addr, Function->Name);
  }

  fs::path branchFixture(const std::string &Format, unsigned Variant,
                         bool I386 = false, bool Spilled = false,
                         bool IncomingFrame = false) {
    const bool COFF = Format == "coff", MachO = Format == "macho";
    const std::string Stem =
        Format + std::to_string(Variant) + (I386 ? "-i386" : "-x64") +
        (Spilled ? "-frame" : "") + (IncomingFrame ? "-incoming" : "");
    const fs::path Source = tmpFile("branch-" + Stem + ".s");
    const fs::path Object = tmpFile("branch-" + Stem + ".o");
    std::ofstream Out(Source);
    Out << (MachO ? ".section __TEXT,__text,regular,pure_instructions\n"
                  : ".text\n")
        << ".globl jt_branch_join\n";
    if (COFF)
      Out << ".def jt_branch_join; .scl 2; .type 32; .endef\n";
    else if (!MachO)
      Out << ".type jt_branch_join,@function\n";
    Out << "jt_branch_join:\n";
    const char *IndexReg = I386 ? "%eax" : "%r10d";
    const char *Index = IncomingFrame ? (I386 ? "16(%ebp)" : "16(%rbp)")
                        : Spilled     ? (I386 ? "-16(%ebp)" : "-16(%rbp)")
                                      : IndexReg;
    const char *Side = I386 ? "%edx" : "%r11d";
    if (Spilled)
      Out << (I386 ? "  push %ebp\n  mov %esp,%ebp\n  sub $32,%esp\n"
                   : "  push %rbp\n  mov %rsp,%rbp\n  sub $32,%rsp\n");
    if (I386)
      Out << (Spilled ? "  mov 8(%ebp),%eax\n  mov 12(%ebp),%edx\n"
                      : "  mov 4(%esp),%eax\n  mov 8(%esp),%edx\n");
    else
      Out << "  lea .Ltable(%rip),%r8\n  mov "
          << (COFF ? (Variant == 8 ? "%rcx" : "%ecx")
                   : (Variant == 8 ? "%rdi" : "%edi"))
          << (Variant == 8 ? ",%r10\n  mov " : ",%r10d\n  mov ")
          << (COFF ? "%edx" : "%esi") << ",%r11d\n";
    if (Spilled && !IncomingFrame)
      Out << "  mov " << IndexReg << ',' << Index << '\n';
    if (Variant == 1)
      Out << "  test " << Side << ',' << Side << "\n  je .Ldispatch\n";
    if (Variant != 7) {
      Out << "  cmpl $" << (Variant == 2 ? 3 : 1) << ',' << Index
          << "\n  jne .Lbound\n  test " << Side << ',' << Side
          << "\n  je .Ldispatch\n  cmp $2," << Side << "\n  je .Ldispatch\n";
      if (Variant == 9)
        Out << "  movabs $0x100000000,%r10\n";
      else if (Spilled)
        Out << "  movl $0," << Index << '\n';
      else
        Out << "  xor " << Index << ',' << Index << '\n';
    }
    Out << ".Lbound:\n";
    if (Variant != 6)
      Out << "  cmpl $2," << Index << '\n'
          << (Variant == 3 ? "  jg .Ldefault\n" : "  ja .Ldefault\n");
    if (Variant == 4)
      Out << "  movb $255,"
          << (Spilled ? Index
              : I386  ? "%al"
                      : "%r10b")
          << '\n';
    if (Variant == 5)
      Out << "  incl " << Index << '\n';
    Out << ".Ldispatch:\n";
    if (Spilled) {
      // This unrelated push must not erase the guarded slot's identity.
      Out << "  push $0\n";
      if (Variant == 10)
        Out << "  mov " << Side << ',' << Index << '\n';
      if (Variant == 11)
        Out << (I386 ? "  mov %dl," : "  mov %r11b,")
            << (IncomingFrame ? "17" : "-15")
            << (I386 ? "(%ebp)\n" : "(%rbp)\n");
      if (Variant == 12)
        Out << "  call guard_memory_helper\n";
      if (Variant == 13)
        Out << (I386 ? "  movl $7,(%ecx)\n" : "  movl $7,(%r9)\n");
      Out << "  mov " << Index << ',' << IndexReg << '\n';
    }
    if (I386)
      Out << "  jmp *.Ltable(,%eax,4)\n";
    else
      Out << "  movslq (%r8,%r10,4),%rax\n  add %r8,%rax\n  jmp *%rax\n";
    for (unsigned I = 0; I < 3; ++I)
      Out << ".Lcase" << I << ":\n  mov $" << I + 10 << ",%eax\n"
          << (Spilled ? "  leave\n" : "") << "  ret\n";
    Out << ".Ldefault:\n  mov $99,%eax\n"
        << (Spilled ? "  leave\n" : "") << "  ret\n";
    if (!COFF && !MachO)
      Out << ".size jt_branch_join,.-jt_branch_join\n";
    Out << (MachO  ? ".section __TEXT,__const\n"
            : COFF ? ".section .rdata,\"dr\"\n"
                   : ".section .rodata\n")
        << ".p2align 2\n.Ltable:\n";
    for (unsigned I = 0; I < 3; ++I)
      Out << "  .long .Lcase" << I << (I386 ? "\n" : "-.Ltable\n");
    if (!COFF && !MachO)
      Out << ".section .note.GNU-stack,\"\",@progbits\n";
    Out.close();
    const std::string Triple = (I386 ? "i686" : "x86_64") +
                               std::string(COFF    ? "-pc-windows-msvc"
                                           : MachO ? "-apple-darwin"
                                                   : "-unknown-linux-gnu");
    const auto Built =
        exec(NEVERD_TEST_CLANG,
             {"-target", Triple, "-c", Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    return Object;
  }

  static std::set<neverd::va_t>
  entryInventory(const neverd::BinaryImage &Image) {
    neverd::Decoder Decoder;
    EXPECT_TRUE(Decoder.init(Image.Arch, Image.Mode));
    const auto Functions = neverd::FuncDetector().detect(Image, Decoder);
    std::set<neverd::va_t> Entries;
    for (const auto &[Address, Name] : Functions)
      Entries.insert(Address);
    return Entries;
  }

  fs::path filteredPrefixFixture(const std::string &Format, unsigned Variant,
                                 bool I386) {
    const bool COFF = Format == "coff", MachO = Format == "macho";
    const std::string Stem =
        Format + std::to_string(Variant) + (I386 ? "-i386" : "-x64");
    const auto Source = tmpFile("prefix-" + Stem + ".s");
    const auto Object = tmpFile("prefix-" + Stem + ".o");
    std::ofstream Out(Source);
    Out << (MachO ? ".section __TEXT,__text,regular,pure_instructions\n"
                  : ".text\n")
        << ".globl jt_guard_prefix\n";
    if (COFF)
      Out << ".def jt_guard_prefix; .scl 2; .type 32; .endef\n";
    else if (!MachO)
      Out << ".type jt_guard_prefix,@function\n";
    Out << "jt_guard_prefix:\n";
    if (I386)
      Out << "  mov 4(%esp),%edx\n";
    const char *Address = I386 ? "(%edx)" : COFF ? "(%rcx)" : "(%rdi)";
    auto RangeGuard = [&] {
      Out << "  cmp $" << (Variant == 3 ? 11 : 10) << ','
          << (Variant == 4 ? "%ecx" : "%eax") << '\n';
      if (Variant == 9)
        Out << "  inc %esi\n";
      Out << (Variant == 5   ? "  jg .Ldefault\n"
              : Variant == 3 ? "  jae .Ldefault\n"
                             : "  ja .Ldefault\n");
    };
    if (Variant == 2) {
      Out << "  mov " << Address << ",%eax\n";
      RangeGuard();
    }
    const bool Exclusion = Variant == 1 || Variant == 2 || Variant == 5;
    Out << "  cmpl $"
        << (Exclusion       ? 3
            : Variant == 10 ? 13
                            : 6)
        << ',' << Address
        << (Exclusion ? "\n  je .Ldefault\n" : "\n  jne .Ldefault\n");
    Out << "  mov " << Address << ",%eax\n";
    if (Variant == 8)
      Out << "  test %esi,%esi\n  jne .Ldispatch\n";
    if (Variant != 2 && Variant != 6)
      RangeGuard();
    if (Variant == 7)
      Out << "  mov %esi,%eax\n";
    Out << ".Ldispatch:\n";
    // Relative COFF tables avoid promoting bare absolute case pointers to
    // independent unsized entries. ELF and Mach-O exercise absolute tables.
    if (COFF && I386)
      Out << "  lea .Ltable,%ecx\n  mov (%ecx,%eax,4),%eax\n"
             "  add %ecx,%eax\n  jmp *%eax\n";
    else if (COFF)
      Out << "  lea .Ltable(%rip),%r8\n  movslq (%r8,%rax,4),%rax\n"
             "  add %r8,%rax\n  jmp *%rax\n";
    else if (I386)
      Out << "  jmp *.Ltable(,%eax,4)\n";
    else
      Out << "  lea .Ltable(%rip),%r8\n  jmp *(%r8,%rax,8)\n";
    for (unsigned I = 0; I < 11; ++I) {
      Out << ".Lcase" << I << ":\n";
      if (I == 6)
        Out << "  call prefix_helper\n";
      Out << "  mov $" << I + 10 << ",%eax\n  ret\n";
    }
    Out << ".Ldefault:\n  mov $99,%eax\n  ret\n";
    if (!COFF && !MachO)
      Out << ".size jt_guard_prefix,.-jt_guard_prefix\n";
    Out << (MachO  ? ".section __TEXT,__const\n"
            : COFF ? ".section .rdata,\"dr\"\n"
                   : ".section .rodata\n")
        << ".p2align 3\n.Ltable:\n";
    for (unsigned I = 0; I < 11; ++I)
      Out << (COFF || I386 ? "  .long " : "  .quad ") << ".Lcase" << I
          << (COFF ? "-.Ltable\n" : "\n");
    Out << (MachO ? ".section __TEXT,__text,regular,pure_instructions\n"
                  : ".text\n")
        << ".globl prefix_helper\n";
    if (COFF)
      Out << ".def prefix_helper; .scl 2; .type 32; .endef\n";
    else if (!MachO)
      Out << ".type prefix_helper,@function\n";
    Out << "prefix_helper:\n  ret\n";
    if (!COFF && !MachO)
      Out << ".size prefix_helper,.-prefix_helper\n"
             ".section .note.GNU-stack,\"\",@progbits\n";
    Out.close();
    const std::string Triple = (I386 ? "i686" : "x86_64") +
                               std::string(COFF    ? "-pc-windows-msvc"
                                           : MachO ? "-apple-darwin"
                                                   : "-unknown-linux-gnu");
    const auto Built =
        exec(NEVERD_TEST_CLANG,
             {"-target", Triple, "-c", Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    return Object;
  }

  // bash's expand_subscript_string helper enters its 97-case dispatch from a
  // zero byte that skips the range guard, so no guard dominates the load.
  // Variant 1 sends one value past the table down that path instead,
  // variant 2 adds an unrelated compare literal of 254, variant 3 enters the
  // dispatch with an unchecked byte, and variant 4 guards a 16-bit value, so
  // the lane's width bounds nothing.
  fs::path wideFixture(unsigned Cases, unsigned Variant = 0) {
    const std::string Stem =
        "wide" + std::to_string(Cases) + '-' + std::to_string(Variant);
    const fs::path Source = tmpFile(Stem + ".s");
    const fs::path Object = tmpFile(Stem + ".o");
    std::ofstream Out(Source);
    Out << ".text\n.globl jt_wide_join\n.type jt_wide_join,@function\n"
           "jt_wide_join:\n  movzbl %dil,%r10d\n";
    if (Variant == 1)
      Out << "  cmp $" << Cases + 1 << ",%r10d\n  je .Ldispatch\n";
    else if (Variant == 3)
      Out << "  testl %edx,%edx\n  jne .Ldispatch\n";
    else
      Out << "  test %r10b,%r10b\n  je .Ldispatch\n";
    Out << (Variant == 4 ? "  movzwl %si,%r10d\n" : "  movzbl %sil,%r10d\n")
        << "  cmp $" << Cases - 1
        << ",%r10d\n  ja .Ldefault\n"
           ".Ldispatch:\n  lea .Ltable(%rip),%r8\n"
           "  movslq (%r8,%r10,4),%rax\n  add %r8,%rax\n  jmp *%rax\n";
    for (unsigned I = 0; I < Cases; ++I)
      Out << ".Lcase" << I << ":\n  mov $" << I + 1000 << ",%eax\n  ret\n";
    Out << (Variant == 2 ? ".Ldefault:\n  cmp $254,%edx\n  sete %al\n"
                           "  movzbl %al,%eax\n  ret\n"
                         : ".Ldefault:\n  mov $99,%eax\n  ret\n")
        << ".size jt_wide_join,.-jt_wide_join\n"
           ".section .rodata\n.p2align 2\n.Ltable:\n";
    for (unsigned I = 0; I < Cases; ++I)
      Out << "  .long .Lcase" << I << "-.Ltable\n";
    Out << ".section .note.GNU-stack,\"\",@progbits\n";
    Out.close();
    const auto Built =
        exec(NEVERD_TEST_CLANG, {"-target", "x86_64-unknown-linux-gnu", "-c",
                                 Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    return Object;
  }
};

TEST_F(JumpTableJoinedGuard, AStricterFilterKeepsAnIndependentDenseGuard) {
  for (const std::string Format : {"elf", "coff", "macho"})
    for (bool I386 : {false, true}) {
      if (I386 && Format == "macho")
        continue;
      for (unsigned Variant : {0u, 1u, 2u, 3u}) {
        SCOPED_TRACE(Format + ':' + std::to_string(I386) + ':' +
                     std::to_string(Variant));
        auto Image =
            neverd::loadBinary(filteredPrefixFixture(Format, Variant, I386));
        ASSERT_TRUE(static_cast<bool>(Image))
            << llvm::toString(Image.takeError());
        const auto Entries = entryInventory(*Image);
        neverd::CFGBuilder Builder;
        Builder.setKnownFuncEntries(&Entries);
        const auto Low = build(*Image, Builder, "jt_guard_prefix");
        EXPECT_EQ(Low.JumpTables.size(), 1u);
        if (Low.JumpTables.empty())
          continue;
        EXPECT_EQ(Low.JumpTables.front().Targets.size(), 11u);
        EXPECT_EQ(Low.JumpTables.front().SlotIndices,
                  (std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10}));
        EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
        neverd::CFGBuilder Exhausted;
        Exhausted.setKnownFuncEntries(&Entries);
        Exhausted.setMaskFixedPointEvidenceBudgetForTesting(1);
        const auto Short = build(*Image, Exhausted, "jt_guard_prefix");
        EXPECT_TRUE(Short.JumpTables.empty());
        EXPECT_TRUE(Short.EverPublishedJumpTableBranchAddresses.empty());
      }
    }
}

TEST_F(JumpTableJoinedGuard, FilteredGuardStillNeedsItsOwnCompleteProof) {
  for (const std::string Format : {"elf", "coff", "macho"})
    for (unsigned Variant : {4u, 5u, 6u, 7u, 8u, 9u, 10u}) {
      SCOPED_TRACE(Format + ':' + std::to_string(Variant));
      auto Image =
          neverd::loadBinary(filteredPrefixFixture(Format, Variant, false));
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      const auto Entries = entryInventory(*Image);
      neverd::CFGBuilder Builder;
      Builder.setKnownFuncEntries(&Entries);
      const auto Low = build(*Image, Builder, "jt_guard_prefix");
      EXPECT_TRUE(Low.JumpTables.empty());
    }
}

TEST_F(JumpTableJoinedGuard,
       EqualityAndRangePathsJoinWithoutOneDominatingGuard) {
  for (const std::string Format : {"elf", "coff", "macho"})
    for (bool I386 : {false, true}) {
      if (I386 && Format == "macho")
        continue;
      SCOPED_TRACE(Format + (I386 ? ":i386" : ":x64"));
      auto Image = neverd::loadBinary(branchFixture(Format, 0, I386));
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      neverd::CFGBuilder Builder;
      const auto Low = build(*Image, Builder, "jt_branch_join");
      ASSERT_EQ(Low.JumpTables.size(), 1u);
      EXPECT_EQ(Low.JumpTables.front().Targets.size(), 3u);
      EXPECT_EQ(Low.JumpTables.front().SlotIndices,
                (std::vector<uint32_t>{0, 1, 2}));
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    }
}

TEST_F(JumpTableJoinedGuard,
       JoinedPathsCannotBorrowLiteralsOrPhysicalCapacity) {
  for (const std::string Format : {"elf", "coff", "macho"})
    for (unsigned Variant : {1u, 2u, 3u, 4u, 5u, 6u, 8u, 9u}) {
      SCOPED_TRACE(Format + ':' + std::to_string(Variant));
      auto Image = neverd::loadBinary(branchFixture(Format, Variant));
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      neverd::CFGBuilder Builder;
      const auto Low = build(*Image, Builder, "jt_branch_join");
      EXPECT_TRUE(Low.JumpTables.empty());
    }
}

TEST_F(JumpTableJoinedGuard, StoredSelectorsJoinEqualityAndRange) {
  for (const std::string Format : {"elf", "coff", "macho"})
    for (bool I386 : {false, true}) {
      if (I386 && Format == "macho")
        continue;
      SCOPED_TRACE(Format + (I386 ? ":i386" : ":x64"));
      auto Image = neverd::loadBinary(branchFixture(Format, 0, I386, true));
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      neverd::CFGBuilder Builder;
      const auto Low = build(*Image, Builder, "jt_branch_join");
      ASSERT_EQ(Low.JumpTables.size(), 1u);
      EXPECT_EQ(Low.JumpTables.front().SlotIndices,
                (std::vector<uint32_t>{0, 1, 2}));
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    }
}

TEST_F(JumpTableJoinedGuard, StoredSelectorsRejectStaleOrUnboundedPaths) {
  for (const std::string Format : {"elf", "coff", "macho"})
    for (bool I386 : {false, true})
      for (unsigned Variant : {1u, 2u, 3u, 4u, 5u, 6u, 10u, 11u, 12u, 13u}) {
        if (I386 && Format == "macho")
          continue;
        SCOPED_TRACE(Format + (I386 ? ":i386:" : ":x64:") +
                     std::to_string(Variant));
        auto Image =
            neverd::loadBinary(branchFixture(Format, Variant, I386, true));
        ASSERT_TRUE(static_cast<bool>(Image))
            << llvm::toString(Image.takeError());
        neverd::CFGBuilder Builder;
        const auto Low = build(*Image, Builder, "jt_branch_join");
        EXPECT_TRUE(Low.JumpTables.empty());
      }
}

TEST_F(JumpTableJoinedGuard, ObservedSelectorsJoinOnlyCheckedPaths) {
  // Incoming stack bytes have no writer in this function. Their checked reads
  // still bound a later reload after a disjoint PUSH on every incoming arm.
  for (const std::string Format : {"elf", "coff", "macho"})
    for (bool I386 : {false, true})
      for (unsigned Variant :
           {0u, 1u, 2u, 3u, 4u, 5u, 6u, 10u, 11u, 12u, 13u}) {
        if (I386 && Format == "macho")
          continue;
        SCOPED_TRACE(Format + (I386 ? ":i386:" : ":x64:") +
                     std::to_string(Variant));
        auto Image = neverd::loadBinary(
            branchFixture(Format, Variant, I386, true, true));
        ASSERT_TRUE(static_cast<bool>(Image))
            << llvm::toString(Image.takeError());
        neverd::CFGBuilder Builder;
        const auto Low = build(*Image, Builder, "jt_branch_join");
        if (Variant) {
          EXPECT_TRUE(Low.JumpTables.empty());
        } else {
          ASSERT_EQ(Low.JumpTables.size(), 1u);
          EXPECT_EQ(Low.JumpTables.front().SlotIndices,
                    (std::vector<uint32_t>{0, 1, 2}));
          EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
        }
      }
}

TEST_F(JumpTableJoinedGuard, UnrelatedRelocationsLeaveBoundaryProofBudget) {
  auto Image = neverd::loadBinary(branchFixture("coff", 7, true));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  neverd::CFGBuilder BaselineBuilder;
  const auto Baseline = build(*Image, BaselineBuilder, "jt_branch_join");
  ASSERT_EQ(Baseline.JumpTables.size(), 1u);

  // These real immediate fields belong to unrelated code and name data far
  // from the table. None can bound this candidate's relocation run.
  neverd::Segment Text;
  Text.VA = 0x10000000;
  Text.Flags =
      neverd::SegmentFlags::Readable | neverd::SegmentFlags::Executable;
  constexpr neverd::va_t DataVA = 0x20000000;
  for (unsigned I = 0; I < 4096; ++I) {
    const auto Field = Text.VA + Text.Data.size() + 1;
    Text.Data.insert(Text.Data.end(), {0xb8, 0, 0, 0, 0x20});
    Image->DataAddressRelocOperands[Field] = {DataVA, DataVA, 4, DataVA};
  }
  Text.Data.push_back(0xc3);
  Text.Size = Text.FileSz = Text.Data.size();
  Image->Segments.push_back(std::move(Text));
  neverd::Segment Data;
  Data.VA = DataVA;
  Data.Flags = neverd::SegmentFlags::Readable;
  Data.Size = Data.FileSz = 4;
  Data.Data.resize(Data.Size);
  Image->Segments.push_back(std::move(Data));
  for (unsigned I = 0; I < 8192; ++I) {
    neverd::Import Import;
    Import.Module = "unrelated";
    Import.Name = "external_" + std::to_string(I);
    Import.IATAddr = 0x30000000 + I * 4;
    Image->Imports.push_back(std::move(Import));
  }
  neverd::CFGBuilder Builder;
  const auto Low = build(*Image, Builder, "jt_branch_join");
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets,
            Baseline.JumpTables.front().Targets);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JumpTableJoinedGuard, WritableKernelOffsetsUseTheActualLoad) {
  if (!llvm::sys::findProgramByName("ld.lld"))
    GTEST_SKIP() << "the linked fixture needs ld.lld";
  const auto Source = tmpFile("relative.s");
  const auto Object = tmpFile("relative.o");
  const auto Binary = tmpFile("relative");
  std::ofstream Out(Source);
  // Duplicate slots have the same run-time label. The compact offset can
  // have its sign bit set; a full-width word can address an earlier case.
  for (unsigned W : {1u, 2u, 4u}) {
    auto Name = "dispatch" + std::to_string(W);
    Out << ".text\n.globl " << Name << "\n.type " << Name << ",@function\n"
        << Name
        << ":\n  cmp w0,#3\n  b.hi 3f\n"
           "  adr x9,9f\n  adr x10,4f\n";
    if (W == 4)
      Out << "  ldrsw x11,[x9,w0,uxtw #2]\n  add x10,x10,x11\n";
    else
      Out << (W == 1 ? "  ldrb w11,[x9,w0,uxtw]\n"
                     : "  ldrh w11,[x9,w0,uxtw #1]\n")
          << "  add x10,x10,x11,lsl #2\n";
    Out << "  br x10\n";
    if (W != 4)
      Out << "4:\n";
    Out << "1:\n  mov w0,#1\n  ret\n";
    if (W == 4)
      Out << "4:\n";
    else
      Out << "  .space " << (W == 1 ? 512 : 131072) - 8 << "\n";
    Out << "2:\n  mov w0,#2\n  ret\n3:\n  mov w0,#3\n  ret\n"
           ".size "
        << Name << ",.-" << Name
        << "\n.section .rodata,\"a\",@progbits\n.p2align 2\n9:\n";
    if (W == 4)
      Out << "  .word 1b-4b,2b-4b,1b-4b,3b-4b\n";
    else
      Out << (W == 1 ? "  .byte " : "  .short ") << "0,(2b-4b)/4,0,(3b-4b)/4\n";
  }
  Out.close();
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"-target", "aarch64-linux-gnu", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  const auto Linked = exec(
      "ld.lld", {"-e", "dispatch1", Object.string(), "-o", Binary.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  auto Image = neverd::loadBinary(Binary);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  Image->AArch64LinuxKernel =
      std::make_shared<neverd::AArch64LinuxKernelMetadata>();
  for (unsigned W : {1u, 2u, 4u}) {
    SCOPED_TRACE(W);
    neverd::CFGBuilder Builder;
    auto Low = build(*Image, Builder, ("dispatch" + std::to_string(W)).c_str());
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    auto &JT = Low.JumpTables.front();
    ASSERT_EQ(JT.Targets.size(), 4u);
    ASSERT_EQ(JT.AuthenticatedTableLoads.size(), 1u);
    const auto convert = [&] {
      neverd::LowToMedConverter Converter;
      Converter.setBinaryImage(&*Image);
      return Converter.convert(Low, Image->Arch, Image->abiFormat());
    };
    // The module inventory invalidates the static mapping, not the
    // arithmetic from the byte(s) actually read to the branch target.
    EXPECT_FALSE(convert().JumpTables.front().ValueDispatch);
    JT.MutatedUnsafe = true;
    Low.UnsafeIndirectBranchAddresses.insert(JT.InsnAddr);
    const auto Med = convert();
    ASSERT_EQ(Med.JumpTables.size(), 1u);
    const auto &Dynamic = Med.JumpTables.front();
    EXPECT_TRUE(Med.UnsafeIndirectBranchAddresses.contains(JT.InsnAddr));
    ASSERT_TRUE(Dynamic.ValueDispatch);
    EXPECT_TRUE(Dynamic.MutatedUnsafe);
    EXPECT_FALSE(JT.ValueDispatch);
    EXPECT_EQ(Dynamic.Targets,
              (std::vector<neverd::va_t>{JT.Targets[0], JT.Targets[1],
                                         JT.Targets[3]}));
    const int64_t Second = W == 4 ? 0 : W == 1 ? 128 : 32768;
    EXPECT_EQ(Dynamic.CaseLabels,
              (std::vector<int64_t>{W == 4 ? -8 : 0, Second,
                                    Second + (W == 4 ? 8 : 2)}));
    ASSERT_EQ(Dynamic.SelectorUseRefs.size(), 1u);
    EXPECT_EQ(Dynamic.SelectorUseRefs.front().Addr, JT.TableLoadAddr);
    ASSERT_EQ(Med.SwitchSelectorPlans.size(), 1u);
    EXPECT_EQ(Med.SwitchSelectorPlans.begin()->second.Selector.Size, W);

    for (auto PC : {JT.BaseAddr, JT.TableLoadAddr}) {
      Image->BytePatchRanges.emplace_back(PC, 1);
      EXPECT_FALSE(convert().JumpTables.front().ValueDispatch);
      Image->BytePatchRanges.pop_back();
    }
    ++JT.AuthenticatedTableLoads.front().Seq;
    EXPECT_FALSE(convert().JumpTables.front().ValueDispatch);
    --JT.AuthenticatedTableLoads.front().Seq;
    JT.Targets[2] = JT.Targets[1];
    EXPECT_FALSE(convert().JumpTables.front().ValueDispatch);
  }
}

TEST_F(JumpTableJoinedGuard,
       ReadonlyBinarySearchProvesTheSelectorAndReturnProtection) {
  if (!llvm::sys::findProgramByName("ld.lld"))
    GTEST_SKIP() << "the linked fixture needs ld.lld";
  auto Image = neverd::loadBinary(readonlyFixture(0));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  neverd::CFGBuilder Builder;
  const auto Low = build(*Image, Builder);
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().Targets.size(), 3u);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  neverd::LowToMedConverter Converter;
  Converter.setBinaryImage(&*Image);
  auto Med = Converter.convert(Low, Image->Arch, Image->abiFormat());
  neverd::markSourceStackAccesses(Med, Image->Arch, Image->abiFormat());
  EXPECT_TRUE(neverd::findAArch64ReturnProtection(Med, Image->abiFormat()));
}

TEST_F(JumpTableJoinedGuard,
       ReadonlySearchRejectsMutableUnknownAndPoisonedSelectors) {
  if (!llvm::sys::findProgramByName("ld.lld"))
    GTEST_SKIP() << "the linked fixture needs ld.lld";
  for (unsigned Variant : {1u, 2u, 3u}) {
    SCOPED_TRACE(Variant);
    auto Image = neverd::loadBinary(readonlyFixture(Variant));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    neverd::CFGBuilder Builder;
    const auto Low = build(*Image, Builder);
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

TEST_F(JumpTableJoinedGuard, CountedDispatchNeedsAClosedUnitStepLatch) {
  if (!llvm::sys::findProgramByName("ld.lld"))
    GTEST_SKIP() << "the linked fixture needs ld.lld";
  const auto Source = tmpFile("counted.s");
  const auto Object = tmpFile("counted.o");
  const auto Binary = tmpFile("counted");
  std::ofstream Out(Source);
  auto Emit = [&](const char *Name, const char *Entry, const char *Arm,
                  const char *Step = "add w9,w9,#1", const char *Back = "b.ne",
                  const char *Read = "ich_vtr_el2",
                  const char *Compare = "sub x8,x8,#32\n  cmp w10,w9",
                  bool Follow = false, const char *Exit = nullptr) {
    Out << ".text\n.globl " << Name << "\n.type " << Name << ",%function\n"
        << Name << ":\n  " << Entry << "\n  mrs x8," << Read << R"(
  ubfx w8,w8,#26,#3
  sub w10,w8,#4
  cmp w10,#7
)" << (Exit ? "  b.ls 2f\n  mov w16,#255\n  b 8f\n2:" : "  b.hi 8f")
        << R"(
  mov w11,#1
  mov x8,xzr
  mov w9,wzr
  lsl w10,w11,w10
  adrp x11,9f
  add x11,x11,:lo12:9f
3:
  mov w12,w9
4:
  adr x13,.
  ldrsw x14,[x11,x12,lsl #2]
  add x13,x13,x14
  br x13
5:
  mrs x15,ich_ap0r0_el2
  b 6f
  mrs x15,ich_ap0r1_el2
  b 6f
  mrs x15,ich_ap0r2_el2
  b 6f
  mrs x15,ich_ap0r3_el2
  )" << Arm
        << "\n6:\n  cbnz w15," << (Follow || Exit ? "1f" : "8f") << "\n  "
        << Step << "\n7:\n  " << Compare << "\n  " << Back << " 3b\n";
    if (Exit)
      Out << "  b 8f\n1:\n  " << Exit << "\n";
    Out << "8:\n  ret\n";
    // A nonzero arm retains the copied, zero-extended selector in X12.
    // The second comparison is on W9, which is overwritten before the use.
    if (Follow)
      Out << R"(
1:
  cmp w9,#3
  b.hi 8b
  mov w9,#1
  adrp x11,7f
  add x11,x11,:lo12:7f
  adr x13,.
  ldrsw x14,[x11,x12,lsl #2]
  add x13,x13,x14
  br x13
  .rept 4
  mov w0,#0
  ret
  .endr
)";
    Out << ".size " << Name << ",.-" << Name
        << "\n.section .rodata,\"a\",%progbits\n.p2align 2\n9:\n"
           "  .word 5b-4b,5b-4b+8,5b-4b+16,5b-4b+24\n";
    if (Follow)
      Out << "7:\n  .word 16,24,32,40\n";
    Out << "  .word 0x7fffffff\n";
  };
  Emit("normal", "nop", "nop");
  Emit("bad_case", "nop", "mov w9,w4");
  Emit("bad_count", "nop", "mov w10,w4");
  Emit("bad_base", "nop", "mov x11,x4");
  Emit("bad_step", "nop", "nop", "add w9,w9,#2");
  Emit("bad_back", "nop", "nop", "add w9,w9,#1", "b.eq");
  Emit("bad_jump", "nop", "cbnz w1,7f");
  Emit("bad_entry", "cbnz w4,3f", "nop");
  Emit("bad_latch", "cbnz w4,7f", "nop");
  Emit("bad_flags", "nop", "nop", "add w9,w9,#1", "b.ne", "ich_vtr_el2",
       "cmp w10,w9\n  cmp w4,#1");
  Emit("other", "nop", "nop", "add w9,w9,#1", "b.ne", "ich_vmcr_el2");
  auto Follow = [&](const char *Name, const char *Entry, const char *Arm) {
    Emit(Name, Entry, Arm, "add w9,w9,#1", "b.ne", "ich_vtr_el2",
         "sub x8,x8,#32\n  cmp w10,w9", true);
  };
  Follow("fanout", "nop", "nop");
  Follow("stale", "nop", "mov w12,w4");
  Follow("high_overwrite", "nop", "movk x12,#1,lsl #32");
  Follow("unchecked", "cbz w3,1f", "nop");
  auto Split = [&](const char *Name, const char *Entry, const char *Exit) {
    Emit(Name, Entry, "nop", "add w9,w9,#1", "b.ne", "ich_vtr_el2",
         "cmp w10,w9\n  sub x8,x8,#32", false, Exit);
  };
  Split("inverted", "nop", "rbit x9,x15\n  clz x9,x9");
  Split("bad_setup", "cbz w3,2f", "nop");
  Split("bad_tail", "nop", "cbnz w15,3b");
  Split("bad_tail_step", "nop", "cbnz w15,7b");
  // The default step is valid in every case. No control-transfer ALT
  // exists; a boot-time data change alone can invalidate the bound.
  auto Patch = [&](const char *Record, const char *Install) {
    Out << ".section .altinstructions,\"a\",%progbits\n.balign 4\n"
           ".long 10b - .\n.long 11f - .\n"
        << Record
        << "\n.section .altinstr_replacement,\"ax\",%progbits\n11:\n  "
        << Install << "\n";
  };
  auto PatchStep = [&](const char *Name, const char *Record) {
    Emit(Name, "nop", "nop", "10:\n  add w9,w9,#1");
    Patch(Record, "add w9,w9,#2");
  };
  PatchStep("patched_step", ".short 2\n.byte 4,4");
  PatchStep("opaque_callback", ".short 0x8002\n.byte 4,0");
  PatchStep("bad_patch", ".short 2\n.byte 4,8");
  PatchStep("empty_patch", ".short 2\n.byte 0,0");
  Emit("patched_read", "nop\n10:", "nop");
  Patch(".short 2\n.byte 4,4", "mrs x8,ich_vmcr_el2");
  Emit("patched_extract", "nop", "nop", "add w9,w9,#1", "b.ne",
       "ich_vtr_el2\n10:");
  Patch(".short 2\n.byte 4,4", "mov w8,#7");
  Emit("before_read", "10: nop", "nop");
  Patch(".short 2\n.byte 4,4", "mov w8,#7");
  Out.close();
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"-target", "aarch64-linux-gnu", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  const auto Linked =
      exec("ld.lld", {"-e", "normal", Object.string(), "-o", Binary.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  auto Image = neverd::loadBinary(Binary);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  neverd::CFGBuilder Builder;
  const auto Low = build(*Image, Builder, "normal");
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const auto *Entry = Image->findSymbol("normal");
  ASSERT_NE(Entry, nullptr);
  const auto &Targets = Low.JumpTables.front().Targets;
  ASSERT_EQ(Targets.size(), 4u);
  for (unsigned I = 0; I < 4; ++I)
    EXPECT_EQ(Targets[I], Entry->Addr + 68 + 8 * I);
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  ASSERT_NE(Image->AArch64LinuxKernel, nullptr);
  const auto &Kernel = *Image->AArch64LinuxKernel;
  // The MRS substitution is a modeled straight-line alternative. It
  // changes the register supplying the count, so it must still defeat
  // the dispatch proof below, just like the unmodeled step changes.
  const auto *PatchedRead = Image->findSymbol("patched_read");
  ASSERT_NE(PatchedRead, nullptr);
  ASSERT_EQ(Kernel.Alternatives.size(), 1u);
  const auto &Read = Kernel.Alternatives.front();
  EXPECT_EQ(Read.Site, PatchedRead->Addr + 4);
  EXPECT_EQ(Read.Size, 4u);
  EXPECT_EQ(Read.Capability, 2u);
  EXPECT_TRUE(Read.StraightLine);
  EXPECT_FALSE(Read.ReplacementNops);
  for (const auto *Name : {"empty_patch", "before_read"}) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Unaffected;
    EXPECT_EQ(build(*Image, Unaffected, Name).JumpTables.size(), 1u);
  }
  for (const auto Edit : {Targets.front(), Kernel.TableStart}) {
    Image->BytePatchRanges.emplace_back(Edit, 1);
    neverd::CFGBuilder Edited;
    EXPECT_TRUE(build(*Image, Edited, "normal").JumpTables.empty());
    Image->BytePatchRanges.pop_back();
  }
  neverd::CFGBuilder Inverted;
  const auto Taken = build(*Image, Inverted, "inverted");
  ASSERT_EQ(Taken.JumpTables.size(), 1u);
  const auto *SplitEntry = Image->findSymbol("inverted");
  ASSERT_NE(SplitEntry, nullptr);
  ASSERT_EQ(Taken.JumpTables.front().Targets.size(), 4u);
  for (unsigned I = 0; I < 4; ++I)
    EXPECT_EQ(Taken.JumpTables.front().Targets[I],
              SplitEntry->Addr + 76 + 8 * I);
  for (const char *Name :
       {"bad_setup", "bad_tail", "bad_tail_step", "bad_case", "bad_count",
        "bad_base", "bad_step", "bad_back", "bad_jump", "bad_entry",
        "bad_latch", "bad_flags", "other", "patched_step", "opaque_callback",
        "bad_patch", "patched_read", "patched_extract"}) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Rejected;
    EXPECT_TRUE(build(*Image, Rejected, Name).JumpTables.empty());
  }
  for (const char *Name : {"fanout", "stale", "high_overwrite", "unchecked"}) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Next;
    const auto Chained = build(*Image, Next, Name);
    const bool Both = std::string(Name) == "fanout";
    ASSERT_EQ(Chained.JumpTables.size(), Both ? 2u : 1u);
    for (const auto &Table : Chained.JumpTables) {
      ASSERT_EQ(Table.Targets.size(), 4u);
      for (unsigned I = 0; I < 4; ++I)
        EXPECT_EQ(Table.Targets[I], Table.Targets.front() + 8 * I);
    }
  }
}

TEST_F(JumpTableJoinedGuard, RotatedLoopAndFallthroughCasesNeedAllInputs) {
  if (!llvm::sys::findProgramByName("ld.lld"))
    GTEST_SKIP() << "the linked fixture needs ld.lld";
  const auto Source = tmpFile("arm_cases.s");
  const auto Object = tmpFile("arm_cases.o");
  const auto Binary = tmpFile("arm_cases");
  std::ofstream Out(Source);
  auto Begin = [&](const char *Name) {
    Out << ".text\n.globl " << Name << "\n.type " << Name << ",%function\n"
        << Name << ":\n";
  };
  auto End = [&](const char *Name) {
    Out << "8:\n ret\n.size " << Name << ",.-" << Name
        << "\n.section .rodata,\"a\",%progbits\n.p2align 2\n9:\n";
  };
  // The first arm precedes the latch. The other arms branch back to it.
  auto Loop = [&](const char *Name, bool Cap, const char *Step, const char *Arm,
                  const char *Exit = "b.eq 8f",
                  const char *Start = "mov w8,wzr", bool Wide = false) {
    Begin(Name);
    Out << Start << R"(
  adrp x10,9f
  add x10,x10,:lo12:9f
)"
        << (Wide  ? "  mov x9,x0"
            : Cap ? "  mov w9,w0"
                  : "  and w9,w0,#3\n  add w9,w9,#1")
        << R"(
  b 3f
1:
  mov x12,xzr
2:
  )" << Step
        << (Wide ? "\n  cmp x9,x8\n  " : "\n  cmp w9,w8\n  ") << Exit
        << "\n3:\n"
        << (Wide  ? "  cmp x8,#4\n  b.eq 8f\n"
            : Cap ? "  cmp w8,#4\n  b.eq 8f\n"
                  : "")
        << R"(
  mov w11,w8
)" << (Cap ? "  ldr x12,[x0,x8,lsl #3]\n" : "")
        << R"(
4:
  adr x13,.
  ldrsw x14,[x10,x11,lsl #2]
  add x13,x13,x14
  br x13
5:
  mov x12,#1
  b 2b
  mov x12,#2
  b 2b
6:
  )" << Arm
        << "\n  b 2b\n";
    End(Name);
    Out << "  .word 5b-4b,5b-4b+8,1b-4b,6b-4b\n";
  };
  const char *Step = "add w8,w8,#1";
  Loop("masked", false, Step, "nop");
  Loop("capped", true, Step, "nop");
  // The W form writes its X view too; the X form is a single operation.
  Loop("wide", true, "add x8,x8,#1", "nop", "b.eq 8f", "mov x8,xzr", true);
  Loop("flags", true, "adds w8,w8,#1", "nop");
  Loop("wrong_width", true, "add x8,x8,#1", "nop");
  Loop("stride", false, "add w8,w8,#2", "nop");
  Loop("clobber", false, Step, "mov w9,#20");
  Loop("rebase", true, Step, "add x10,x10,#4");
  Loop("skip_cap", true, Step, "b 4b");
  Loop("opposite", false, Step, "nop", "b.ne 8f");
  Loop("start", true, Step, "nop", "b.eq 8f", "mov w8,w1");

  auto Suffix = [&](const char *Name, const char *Exit, const char *Body,
                    const char *Low) {
    Begin(Name);
    Out << R"(
  and w9,w0,#7
  adrp x10,9f
  add x10,x10,:lo12:9f
1:
  adr x11,.
  ldrsw x12,[x10,x9,lsl #2]
  add x11,x11,x12
  br x11
2:
  mov w0,#1
  )" << Exit
        << "\n3:\n  " << Body << R"(
  sub w9,w9,#2
  adrp x10,10f
  add x10,x10,:lo12:10f
4:
  adr x11,.
  ldrsw x12,[x10,x9,lsl #2]
  add x11,x11,x12
  br x11
5:
  .rept 6
    mov w0,w9
    ret
  .endr
)";
    End(Name);
    Out << "  .word 2b-1b," << Low
        << "-1b\n"
           "  .rept 6\n    .word 3b-1b\n  .endr\n10:\n"
           "  .word 5b-4b,5b-4b+8,5b-4b+16,5b-4b+24,5b-4b+32,5b-4b+40\n";
  };
  Suffix("suffix", "b 8f", "mov x2,x9", "2b");
  Suffix("changed", "b 8f", "mov w9,w1", "2b");
  Suffix("reenter", "b 3f", "mov x2,x9", "2b");
  Suffix("low_case", "b 8f", "mov x2,x9", "3b");
  Out.close();
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"-target", "aarch64-linux-gnu", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  const auto Linked = exec("ld.lld", {"-e", "masked", "--no-relax",
                                      Object.string(), "-o", Binary.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  auto Image = neverd::loadBinary(Binary);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  for (const char *Name : {"masked", "capped", "wide"}) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Builder;
    const auto F = build(*Image, Builder, Name);
    ASSERT_EQ(F.JumpTables.size(), 1u);
    ASSERT_EQ(F.JumpTables.front().Targets.size(), 4u);
    EXPECT_TRUE(F.UnsafeIndirectBranchAddresses.empty());
    const auto At = F.JumpTables.front().Targets[2];
    EXPECT_LT(At, F.JumpTables.front().Targets.front());
    Image->BytePatchRanges.emplace_back(At, 1);
    neverd::CFGBuilder Edited;
    EXPECT_TRUE(build(*Image, Edited, Name).JumpTables.empty());
    Image->BytePatchRanges.pop_back();
  }
  for (const char *Name : {"stride", "clobber", "rebase", "skip_cap",
                           "opposite", "start", "flags", "wrong_width"}) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Builder;
    EXPECT_TRUE(build(*Image, Builder, Name).JumpTables.empty());
  }
  for (const char *Name : {"suffix", "changed", "reenter", "low_case"}) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Builder;
    const auto F = build(*Image, Builder, Name);
    const bool Both = std::string(Name) == "suffix";
    ASSERT_EQ(F.JumpTables.size(), Both ? 2u : 1u);
    EXPECT_EQ(F.JumpTables.front().Targets.size(), 8u);
    if (Both) {
      EXPECT_EQ(F.JumpTables.back().Targets.size(), 6u);
      EXPECT_TRUE(F.UnsafeIndirectBranchAddresses.empty());
    }
  }
}

TEST_F(JumpTableJoinedGuard, LargeRangeInventoryPreservesOnlyInteriorTargets) {
  if (!llvm::sys::findProgramByName("ld.lld"))
    GTEST_SKIP() << "the linked fixture needs ld.lld";
  const auto Source = tmpFile("dense.s");
  const auto Object = tmpFile("dense.o");
  const auto Binary = tmpFile("dense");
  std::ofstream Out(Source);
  Out << R"(
.text
.globl dense
.type dense,%function
dense:
  cmp w0,#2035
  b.hi 1f
  mov w8,w0
  adrp x9,3f
  add x9,x9,:lo12:3f
  adr x10,1f
  ldrh w11,[x9,x8,lsl #1]
  add x10,x10,x11,lsl #2
  br x10
1:
  mov w0,#0
  ret
2:
  mov w0,#1
  ret
.size dense,.-dense
.section .rodata,"a",%progbits
.p2align 2
3:
  .rept 1018
  .hword 0,2
  .endr
  .space 16384
)";
  // The pair of equal masks also bounds the copied index when neither
  // definition alone dominates the load. Deliberately leave a long suffix
  // in the same object: physical capacity is not a bound on the selector.
  auto JoinedMasks = [&](const char *Name, const char *Entry,
                         const char *SecondArm) {
    Out << ".text\n.globl " << Name << "\n.type " << Name << ",%function\n"
        << Name << ":\n  " << Entry
        << "\n  cbz w0,1f\n  and w16,w1,#15\n  b 2f\n"
           "1:\n  and w16,w2,#15\n  "
        << SecondArm << R"(
2:
  nop
  mov w8,w16
  adrp x9,4f
  add x9,x9,:lo12:4f
3:
  adr x10,.
  ldrsw x11,[x9,x8,lsl #2]
  add x10,x10,x11
  br x10
5:
  .rept 16
  mov w0,#0
  ret
  .endr
)";
    Out << ".size " << Name << ",.-" << Name << "\n";
  };
  JoinedMasks("copied", "nop", "nop");
  JoinedMasks("bypass", "cbz w5,2f", "nop");
  JoinedMasks("clobbered", "nop", "mov w16,w4");
  Out << ".section .rodata,\"a\",%progbits\n.p2align 2\n4:\n";
  for (unsigned I = 0; I < 16; ++I)
    Out << "  .word 5b-3b+" << 8 * I << "\n";
  Out << "  .space 8800\n";
  Out.close();
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"-target", "aarch64-linux-gnu", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  const auto Linked =
      exec("ld.lld", {"-e", "dense", Object.string(), "-o", Binary.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  auto Image = neverd::loadBinary(Binary);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  // Multiply a large, unrelated range inventory by the physical slot
  // count: full rescans exceed the budget, ordered interior lookups do not.
  ASSERT_TRUE(Image->KnownCodeRanges.empty());
  const auto *Entry = Image->findSymbol("dense");
  ASSERT_NE(Entry, nullptr);
  constexpr unsigned RangeCount = 70000;
  ASSERT_GT(Entry->Addr, RangeCount * 4);
  Image->KnownCodeRanges.reserve(RangeCount + 1);
  for (unsigned I = 1; I <= RangeCount; ++I)
    Image->KnownCodeRanges.emplace_back(4 * I, 4 * I + 4);
  auto Resolve = [&](const char *Name) {
    neverd::ExecutableCodeOwnerIndex Owners(*Image);
    neverd::CFGBuilder Builder;
    Builder.setExecutableCodeOwnerIndex(&Owners);
    return build(*Image, Builder, Name);
  };
  const auto Low = Resolve("dense");
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  const auto &Targets = Low.JumpTables.front().Targets;
  ASSERT_EQ(Targets.size(), 2036u);
  for (unsigned I = 0; I < Targets.size(); ++I)
    EXPECT_EQ(Targets[I], Entry->Addr + 36 + 8 * (I % 2));

  const auto Joined = Resolve("copied");
  ASSERT_EQ(Joined.JumpTables.size(), 1u);
  const auto &Cases = Joined.JumpTables.front().Targets;
  ASSERT_EQ(Cases.size(), 16u);
  for (unsigned I = 0; I < Cases.size(); ++I)
    EXPECT_EQ(Cases[I], Cases.front() + 8 * I);
  EXPECT_TRUE(Resolve("bypass").JumpTables.empty());
  EXPECT_TRUE(Resolve("clobbered").JumpTables.empty());

  // Sized symbols also occupy an inventory in a linked kernel. The same
  // interior targets still live entirely in the executable text section.
  Image->Symbols.reserve(Image->Symbols.size() + RangeCount);
  for (unsigned I = 1; I <= RangeCount; ++I)
    Image->Symbols.push_back(neverd::Symbol::makeFunc(4 * I, 4));
  const auto LinkedDense = Resolve("dense");
  ASSERT_EQ(LinkedDense.JumpTables.size(), 1u);
  EXPECT_EQ(LinkedDense.JumpTables.front().Targets, Targets);

  // A table can also dispatch into a sized function in a coarse executable
  // mapping without an executable section. Validate every whole instruction
  // against a single metadata owner, not just the first byte.
  const auto *Text = Image->getSectionFor(Targets.front());
  ASSERT_NE(Text, nullptr);
  for (auto &Sec : Image->Sections)
    if (&Sec == Text)
      Sec.Flags = neverd::SegmentFlags::Readable;
  ASSERT_FALSE(Image->isCodeRange(Targets.front(), 4));
  ASSERT_TRUE(Image->hasExecutableCodeOwnerRange(Targets.front(), 4));
  const auto MetadataOnly = Resolve("dense");
  ASSERT_EQ(MetadataOnly.JumpTables.size(), 1u);
  EXPECT_EQ(MetadataOnly.JumpTables.front().Targets, Targets);

  // An exact range start must still reject the whole table, not just its
  // odd slots. Rebuild the owner index after changing the metadata.
  Image->KnownCodeRanges.emplace_back(Targets[1], Targets[1] + 8);
  EXPECT_TRUE(Resolve("dense").JumpTables.empty());
}

TEST_F(JumpTableJoinedGuard, NarrowJoinedLanesKeepOnlyProvenUnsignedRanges) {
  if (!llvm::sys::findProgramByName("ld.lld"))
    GTEST_SKIP() << "the linked fixture needs ld.lld";
  const auto Source = tmpFile("joined-lanes.s");
  const auto Object = tmpFile("joined-lanes.o");
  const auto Binary = tmpFile("joined-lanes");
  std::ofstream Out(Source);
  auto Begin = [&](const char *Name) {
    Out << ".text\n.globl " << Name << "\n.type " << Name << ",%function\n"
        << Name << ":\n";
  };
  auto Dispatch = [&](const char *Name) {
    Out << "  adrp x9,6f\n  add x9,x9,:lo12:6f\n"
           "4:\n  adr x10,.\n  ldrsw x11,[x9,x8,lsl #2]\n"
           "  add x10,x10,x11\n  br x10\n5:\n";
    // Every slot contains a valid target, even beyond the proved range.
    for (unsigned I = 0; I < 8; ++I)
      Out << "  mov w0,#" << I + 1 << "\n  ret\n";
    Out << ".size " << Name << ",.-" << Name
        << "\n.section .rodata,\"a\",%progbits\n.p2align 2\n6:\n";
    for (unsigned I = 0; I < 8; ++I)
      Out << "  .word 5b-4b+" << 8 * I << "\n";
    // Do not let the next fixture accidentally supply 248 additional
    // valid relative targets for a selector that is only byte-bounded.
    Out << "  .word 0x7fffffff\n";
  };
  // One edge copies the bounded W lane; another intersects it with the
  // result of an independent speculation barrier before the join.
  auto Masked = [&](const char *Name, const char *Compare, const char *Join) {
    Begin(Name);
    Out << "  ldr x24,[x0]\n"
        << Compare
        << "  mov w0,#99\n  ret\n1:\n  cbz x2,2f\n  mov x4,x2\n"
           "2:\n  mov w8,w20\n  tbz w1,#1,3f\n"
           "  and x8,x24,#0x7fffffff\n  cmp x8,#7\n  ngc x8,xzr\n  csdb\n"
        << Join << "3:\n  mov w8,w8\n";
    Dispatch(Name);
  };
  const char *Bound = "  and w20,w24,#0x7fffffff\n  cmp w20,#6\n  b.ls 1f\n";
  const char *Mask = "  and w8,w20,w8\n";
  Masked("bounded", Bound, Mask);
  Masked("clobber", Bound, "  mov w8,w3\n");
  Masked("too_wide",
         "  mov x20,x24\n  mov x17,#0x700000007\n"
         "  cmp x20,x17\n  b.ls 1f\n",
         Mask);
  Masked("lower", "  and w20,w24,#0x7fffffff\n  cmp w20,#6\n  b.hs 1f\n", Mask);

  // A copy scheduled after the first mask still feeds the guarded table.
  // Neither an intervening source write nor a later copy overwrite does.
  auto Saved = [&](const char *Name, const char *Before, const char *After) {
    Begin(Name);
    Out << "  and w8,w0,#255\n  " << Before << "\n  mov w24,w0\n  " << After
        << "\n  cmp w8,#6\n  b.ls 1f\n  mov w0,#99\n  ret\n"
           "1:\n  and x8,x24,#255\n";
    Dispatch(Name);
  };
  Saved("late_copy", "nop", "nop");
  Saved("changed_source", "mov w0,w3", "nop");
  Saved("changed_copy", "nop", "mov w24,w4");

  // A W guard does not bound a 33-bit index. In particular x8 can be
  // 0x100000000 after a shift by 31, while w8 passes the comparison.
  auto Shifted = [&](const char *Name, const char *Shift) {
    Begin(Name);
    Out << "  mov x8,#-0x400000000\n  add x8,x8,x21,lsl #32\n  " << Shift
        << "\n  cmp w8,#6\n  b.hi 5f\n  sxtw x21,w21\n";
    Dispatch(Name);
  };
  Shifted("upper_word", "lsr x8,x8,#32");
  Shifted("wide_word", "lsr x8,x8,#31");
  Shifted("signed_wide_word", "asr x8,x8,#31");

  // A full W write + X zero extension kills the old selector even if
  // the new source exceeds the value resolver's normal walk depth.
  auto Reuse = [&](const char *Name, const char *First, const char *Second) {
    Begin(Name);
    Out << "  " << First << "\n  cmp w8,#6\n  b.hi 5f\n  " << Second << "\n";
    Dispatch(Name);
  };
  Reuse("fresh_lane", ".rept 144\n  ldr x1,[x1]\n  .endr\n  and w8,w0,#7",
        "and w8,w1,#7");
  Reuse("related_lane", "and w8,w1,#7", "and w8,w1,#7");
  Reuse("overwritten_lane", "and w8,w0,#7", "and w8,w1,#7\n  mov w8,w2");

  // A guarded W reload can only index through X when its high half
  // survived the register-offset store. Check both address operands.
  auto Spill = [&](const char *Name, const char *Store) {
    Begin(Name);
    Out << "  sub sp,sp,#16\n  mov w8,w1\n  str x8,[sp,#8]\n  " << Store
        << "\n  ldr x8,[sp,#8]\n  add sp,sp,#16\n  cmp w8,#6\n  b.hi 5f\n";
    Dispatch(Name);
  };
  Spill("foreign_word", "str w3,[x0,x2,lsl #2]");
  Spill("foreign_byte", "strb w3,[x0,x2]");
  Spill("frame_base", "add x0,sp,#8\n  str w3,[x0,x2,lsl #2]");
  Spill("frame_index", "add x2,sp,#8\n  str w3,[x0,x2]");
  Spill("escaped", "add x10,sp,#8\n  str x10,[x4]\n  str w3,[x0,x2,lsl #2]");
  Spill("overwritten", "str x0,[sp,#8]\n  str w3,[x0,x2,lsl #2]");
  Spill("stack_base", "str x3,[sp,x2,lsl #3]");

  // The deep source is irrelevant only when the branch itself proves
  // the full-width load operand on every path.
  auto Deep = [&](const char *Name, const char *Before, const char *Branch,
                  const char *After) {
    Begin(Name);
    Out << "  .rept 144\n  ldr x8,[x8]\n  .endr\n  " << Before << "\n  "
        << Branch << " 5f\n  " << After << "\n";
    Dispatch(Name);
  };
  Deep("full_guard", "cmp x8,#6", "b.hi", "nop");
  Deep("wrong_guard", "cmp x7,#6", "b.hi", "nop");
  Deep("narrow_guard", "cmp w8,#6", "b.hi", "nop");
  Deep("negative_guard", "cmp x8,#6", "b.ls", "nop");
  Deep("clobber_guard", "cmp x8,#6", "b.hi", "mov x8,x4");
  Deep("extra_entry_guard", "cbnz x5,1f\n  cmp x8,#6", "b.hi", "1:\n  nop");
  Deep("intervening_guard", "cmp x8,#6\n  cmp x5,#6", "b.hi", "nop");

  // Only the PREbits read forces at least one right shift. An adjacent
  // field or a replacement value on just one path can still reach slot 7.
  auto Selector = [&](const char *Name, const char *Source, const char *Shift) {
    Begin(Name);
    Out << "  mov w3,#7\n  " << Source << "\n  " << Shift
        << "\n  and w8,w0,#255\n  lsr w8,w8,w3\n  lsr w8,w8,#5\n"
           "  cmp w2,#8\n  b.eq 5f\n";
    Dispatch(Name);
  };
  const char *PreBits = "bic w3,w3,w4,lsr #26";
  Selector("priority", "mrs x4,ich_vtr_el2", PreBits);
  Selector("priority_near", "mrs x4,ich_vmcr_el2", PreBits);
  Selector("priority_shift", "mrs x4,ich_vtr_el2", "bic w3,w3,w4,lsr #23");
  Selector("priority_clobber", "mrs x4,ich_vtr_el2\n  mov w4,w1", PreBits);
  Selector("priority_join",
           "mrs x4,ich_vtr_el2\n  cbz x2,1f\n  mov w4,w1\n1:", PreBits);

  auto Carry = [&](const char *Name, unsigned Count, const char *Branch,
                   const char *Copy, const char *Index) {
    Begin(Name);
    Out << "  ldr x21,[x0]\n  sub w8,w21,#8\n  cmn w8,#" << Count << "\n  "
        << Branch
        << " 1f\n  mov w0,#99\n  ret\n1:\n"
           "  cbz x2,2f\n  cmp w3,#1\n  b.eq 2f\n  "
        << Copy << "\n2:\n  sub " << Index << ",#1\n";
    Dispatch(Name);
  };
  Carry("rebased", 7, "b.hs", "nop", "w8,w21");
  Carry("wrong_edge", 7, "b.lo", "nop", "w8,w21");
  Carry("wrap", 9, "b.hs", "nop", "w8,w21");
  Carry("hole", 6, "b.hs", "nop", "w8,w21");
  Carry("changed", 7, "b.hs", "mov w21,w3", "w8,w21");
  Carry("unknown_high", 7, "b.hs", "nop", "x8,x21");
  Out.close();
  const auto Assembled =
      exec(NEVERD_TEST_CLANG, {"-target", "aarch64-linux-gnu", "-c",
                               Source.string(), "-o", Object.string()});
  ASSERT_TRUE(Assembled.ok()) << Assembled.err;
  const auto Linked =
      exec("ld.lld", {"-e", "bounded", Object.string(), "-o", Binary.string()});
  ASSERT_TRUE(Linked.ok()) << Linked.err;
  auto Image = neverd::loadBinary(Binary);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  auto ExpectSlots = [&](const char *Name, uint32_t Count) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Builder;
    const auto Low = build(*Image, Builder, Name);
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    std::vector<uint32_t> Expected;
    for (uint32_t I = 0; I < Count; ++I)
      Expected.push_back(I);
    const auto &Table = Low.JumpTables.front();
    EXPECT_EQ(Table.SlotIndices, Expected);
    ASSERT_EQ(Table.Targets.size(), Expected.size());
    for (uint32_t Slot : Expected)
      EXPECT_EQ(Table.Targets[Slot], Table.Targets.front() + Slot * 8);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  };
  ExpectSlots("priority", 4);
  for (const char *Name :
       {"bounded", "rebased", "late_copy", "upper_word", "related_lane",
        "foreign_word", "foreign_byte", "full_guard"})
    ExpectSlots(Name, 7);
  for (const char *Name : {"fresh_lane", "priority_near", "priority_shift",
                           "priority_clobber", "priority_join"})
    ExpectSlots(Name, 8);
  for (const char *Name : {"clobber",
                           "too_wide",
                           "lower",
                           "wrong_edge",
                           "wrap",
                           "hole",
                           "changed",
                           "unknown_high",
                           "changed_source",
                           "changed_copy",
                           "wide_word",
                           "signed_wide_word",
                           "overwritten_lane",
                           "frame_base",
                           "frame_index",
                           "escaped",
                           "overwritten",
                           "stack_base",
                           "wrong_guard",
                           "narrow_guard",
                           "negative_guard",
                           "clobber_guard",
                           "extra_entry_guard",
                           "intervening_guard"}) {
    SCOPED_TRACE(Name);
    neverd::CFGBuilder Builder;
    EXPECT_TRUE(build(*Image, Builder, Name).JumpTables.empty());
  }
}

TEST_F(JumpTableJoinedGuard, SeparateGuardsRecoverExactlyTheDenseCases) {
  for (const std::string Format : {"elf", "coff", "macho"}) {
    for (unsigned Variant : {0u, 1u, 7u}) {
      SCOPED_TRACE(Format + ":" + std::to_string(Variant));
      auto Image = neverd::loadBinary(fixture(Format, Variant));
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      neverd::CFGBuilder Builder;
      const auto Low = build(*Image, Builder);
      ASSERT_EQ(Low.JumpTables.size(), 1u);
      EXPECT_EQ(Low.JumpTables.front().SlotIndices,
                (std::vector<uint32_t>{0, 1, 2}));
      EXPECT_EQ(Low.JumpTables.front().Targets.size(), 3u);
      EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
    }
  }
}

TEST_F(JumpTableJoinedGuard, UncheckedAndChangedInputsRemainUnresolved) {
  for (const std::string Format : {"elf", "coff", "macho"}) {
    for (unsigned Variant : {2u, 3u, 4u, 5u, 6u}) {
      SCOPED_TRACE(Format + ":" + std::to_string(Variant));
      auto Image = neverd::loadBinary(fixture(Format, Variant));
      ASSERT_TRUE(static_cast<bool>(Image))
          << llvm::toString(Image.takeError());
      neverd::CFGBuilder Builder;
      const auto Low = build(*Image, Builder);
      EXPECT_TRUE(Low.JumpTables.empty());
    }
  }
}

TEST_F(JumpTableJoinedGuard, ExhaustedEvidenceCannotKeepProvisionalTargets) {
  for (bool BranchJoin : {false, true}) {
    SCOPED_TRACE(BranchJoin);
    auto Image = neverd::loadBinary(BranchJoin ? branchFixture("elf", 0)
                                               : fixture("elf", 0));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    for (bool SymbolBudget : {false, true}) {
      SCOPED_TRACE(SymbolBudget);
      neverd::CFGBuilder Builder;
      if (SymbolBudget)
        Builder.setFiniteSetSymbolEvidenceBudgetForTesting(0);
      else
        Builder.setMaskFixedPointEvidenceBudgetForTesting(0);
      const auto Low = build(*Image, Builder,
                             BranchJoin ? "jt_branch_join" : "jt_joined_guard");
      EXPECT_TRUE(Low.JumpTables.empty());
      EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
    }
  }
}

TEST_F(JumpTableJoinedGuard, GeneratedSourceExecutesJoinedEqualityAndRange) {
  for (bool Spilled : {false, true}) {
    SCOPED_TRACE(Spilled);
    const fs::path Object = branchFixture("elf", 0, false, Spilled);
    for (unsigned Route : {0u, 1u, 2u}) {
      SCOPED_TRACE(Route);
      const fs::path Source =
          tmpFile(std::string(Spilled ? "frame-joined-" : "branch-joined-") +
                  std::to_string(Route) + ".c");
      std::vector<std::string> Args = {"decompile", Object.string(),
                                       "--func",    "jt_branch_join",
                                       "-o",        Source.string()};
      if (Route)
        Args.push_back("--llvm");
      if (Route == 2)
        Args.push_back("--no-opt");
      const auto Decompiled = exec(ndBin(), Args);
      ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
      std::ofstream Out(Source, std::ios::app);
      Out << R"(
static int check(uint64_t first, uint64_t side) {
  uint32_t index = (uint32_t)first, control = (uint32_t)side;
  if (index == 1 && control != 0 && control != 2) index = 0;
  uint64_t expected = index <= 2 ? index + 10 : 99;
  return jt_branch_join(first, side) != expected;
}
int main(void) {
  for (uint64_t a = 0; a < 256; ++a)
    for (uint64_t b = 0; b < 8; ++b)
      if (check(a, b)) return 1;
  const uint64_t edges[] = {0, 1, 2, 3, UINT64_C(0x80000000), UINT32_MAX,
                            UINT64_C(0x100000000), UINT64_MAX};
  for (unsigned a = 0; a < sizeof(edges)/sizeof(edges[0]); ++a)
    for (unsigned b = 0; b < sizeof(edges)/sizeof(edges[0]); ++b)
      if (check(edges[a], edges[b])) return 2;
  return 0;
}
)";
      Out.close();
      for (const char *Optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(Optimization);
        const auto Exe = tmpExecutable("branch-joined-run");
        const auto Built = exec(
            NEVERD_TEST_CLANG,
            {"-std=c11", Optimization, "-fsanitize=undefined",
             "-fsanitize-trap=undefined", Source.string(), "-o", Exe.string()});
        ASSERT_TRUE(Built.ok()) << Built.err;
        const auto Run = exec(Exe.string(), {});
        EXPECT_TRUE(Run.ok()) << Run.err;
      }
    }
  }
}

TEST_F(JumpTableJoinedGuard, GeneratedSourceExecutesEntryAndLoopSelections) {
  for (unsigned Variant : {0u, 7u}) {
    const fs::path Object = fixture("elf", Variant);
    for (unsigned Route : {0u, 1u, 2u}) {
      SCOPED_TRACE(std::to_string(Variant) + ":" + std::to_string(Route));
      const fs::path Source = tmpFile("joined-" + std::to_string(Variant) +
                                      std::to_string(Route) + ".c");
      std::vector<std::string> Args = {"decompile", Object.string(),
                                       "--func",    "jt_joined_guard",
                                       "-o",        Source.string()};
      if (Route)
        Args.push_back("--llvm");
      if (Route == 2)
        Args.push_back("--no-opt");
      const auto Decompiled = exec(ndBin(), Args);
      ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
      std::ofstream Out(Source, std::ios::app);
      Out << R"(
static int check(uint64_t first, uint64_t next) {
  uint32_t index = (uint32_t)first;
  if (index == 0) index = (uint32_t)next;
  if (index == 0) return 0; /* The original loop does not terminate. */
  uint64_t expected = index <= 2 ? index : 99;
  return jt_joined_guard(first, next) != expected;
}
int main(void) {
  for (uint64_t a = 0; a < 256; ++a)
    for (uint64_t b = 0; b < 256; ++b)
      if (check(a, b)) return 1;
  const uint64_t edges[] = {0, 1, 2, 3, UINT32_MAX,
                            UINT64_C(0x100000000), UINT64_MAX};
  for (unsigned a = 0; a < sizeof(edges)/sizeof(edges[0]); ++a)
    for (unsigned b = 0; b < sizeof(edges)/sizeof(edges[0]); ++b)
      if (check(edges[a], edges[b])) return 2;
  return 0;
}
)";
      Out.close();
      for (const char *Optimization : {"-O0", "-O2"}) {
        SCOPED_TRACE(Optimization);
        const auto Exe = tmpExecutable("joined-run");
        const auto Built = exec(
            NEVERD_TEST_CLANG,
            {"-std=c11", Optimization, "-fsanitize=undefined",
             "-fsanitize-trap=undefined", Source.string(), "-o", Exe.string()});
        ASSERT_TRUE(Built.ok()) << Built.err;
        const auto Run = exec(Exe.string(), {});
        EXPECT_TRUE(Run.ok()) << Run.err;
      }
    }
  }
}

TEST_F(JumpTableJoinedGuard, WideJoinedDomainsKeepEveryCase) {
  // The sizes cross each word of the feasible set and reach the joined
  // ceiling.
  for (unsigned Cases : {63u, 64u, 65u, 97u, 128u, 129u, 173u, 255u}) {
    SCOPED_TRACE(Cases);
    auto Image = neverd::loadBinary(wideFixture(Cases));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    neverd::CFGBuilder Builder;
    const auto Low = build(*Image, Builder, "jt_wide_join");
    ASSERT_EQ(Low.JumpTables.size(), 1u);
    EXPECT_EQ(Low.JumpTables.front().Targets.size(), Cases);
    std::vector<uint32_t> Slots(Cases);
    for (unsigned I = 0; I < Cases; ++I)
      Slots[I] = I;
    EXPECT_EQ(Low.JumpTables.front().SlotIndices, Slots);
    EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

TEST_F(JumpTableJoinedGuard, WideJoinedDomainsRefuseUnboundedOrHoledPaths) {
  // 256 cases of a 16-bit value need a literal past the joined ceiling (a
  // byte index of 256 cases is bounded by its own width). The hole variant's
  // equality path reads one slot past the table. At the ceiling, an
  // unchecked byte can still be 255: a counterexample, not a domain.
  for (auto [Cases, Variant] :
       {std::pair{256u, 4u}, std::pair{97u, 1u}, std::pair{255u, 3u}}) {
    SCOPED_TRACE(std::to_string(Cases) + ':' + std::to_string(Variant));
    auto Image = neverd::loadBinary(wideFixture(Cases, Variant));
    ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
    neverd::CFGBuilder Builder;
    const auto Low = build(*Image, Builder, "jt_wide_join");
    EXPECT_TRUE(Low.JumpTables.empty());
    EXPECT_FALSE(Low.UnsafeIndirectBranchAddresses.empty());
  }
}

TEST_F(JumpTableJoinedGuard, AWideLiteralElsewhereKeepsASmallJoinedDomain) {
  // The literal raises the proposed envelope to the ceiling; the proof still
  // asks only for the three feasible members.
  auto Image = neverd::loadBinary(wideFixture(3, 2));
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  neverd::CFGBuilder Builder;
  const auto Low = build(*Image, Builder, "jt_wide_join");
  ASSERT_EQ(Low.JumpTables.size(), 1u);
  EXPECT_EQ(Low.JumpTables.front().SlotIndices,
            (std::vector<uint32_t>{0, 1, 2}));
  EXPECT_TRUE(Low.UnsafeIndirectBranchAddresses.empty());
}

TEST_F(JumpTableJoinedGuard, GeneratedSourceExecutesAWideJoinedDomain) {
  const fs::path Object = wideFixture(97);
  for (unsigned Route : {0u, 1u, 2u}) {
    SCOPED_TRACE(Route);
    const fs::path Source =
        tmpFile("wide-joined-" + std::to_string(Route) + ".c");
    std::vector<std::string> Args = {"decompile", Object.string(),
                                     "--func",    "jt_wide_join",
                                     "-o",        Source.string()};
    if (Route)
      Args.push_back("--llvm");
    if (Route == 2)
      Args.push_back("--no-opt");
    const auto Decompiled = exec(ndBin(), Args);
    ASSERT_TRUE(Decompiled.ok()) << Decompiled.err;
    std::ofstream Out(Source, std::ios::app);
    Out << R"(
static int check(uint64_t first, uint64_t second) {
  uint32_t entry = (uint8_t)first, index = (uint8_t)second;
  uint64_t expected = entry == 0 ? 1000 : index <= 96 ? 1000 + index : 99;
  return jt_wide_join(first, second) != expected;
}
int main(void) {
  for (uint64_t a = 0; a < 256; ++a)
    for (uint64_t b = 0; b < 256; ++b)
      if (check(a, b)) return 1;
  const uint64_t edges[] = {0, 1, 96, 97, 255, 256, UINT64_C(0x100000000),
                            UINT64_MAX};
  for (unsigned a = 0; a < sizeof(edges)/sizeof(edges[0]); ++a)
    for (unsigned b = 0; b < sizeof(edges)/sizeof(edges[0]); ++b)
      if (check(edges[a], edges[b])) return 2;
  return 0;
}
)";
    Out.close();
    for (const char *Optimization : {"-O0", "-O2"}) {
      SCOPED_TRACE(Optimization);
      const auto Exe = tmpExecutable("wide-joined-run");
      const auto Built = exec(NEVERD_TEST_CLANG,
                              {"-std=c11", Optimization, "-fsanitize=undefined",
                               "-fsanitize-trap=undefined", Source.string(),
                               "-o", Exe.string()});
      ASSERT_TRUE(Built.ok()) << Built.err;
      const auto Run = exec(Exe.string(), {});
      EXPECT_TRUE(Run.ok()) << Run.err;
    }
  }
}

} // namespace

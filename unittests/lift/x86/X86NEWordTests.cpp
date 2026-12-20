//===- X86NEWordTests.cpp - C for a 16-bit NE word result ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Exercise module and exported entries through the CLI. Execute only
/// generated C for these synthetic routines, checking every input word.
//===----------------------------------------------------------------------===//

#include "../../loader/NECodeFixture.h"
#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include "neverd/lift/Limits.h"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace {

using neverd::ne::fixture::build;
using neverd::ne::fixture::Bytes;
using neverd::ne::fixture::Program;

class X86NEWord : public NeverDLiftTest {
protected:
  RunResult runNE(const Program &P,
                  std::vector<std::string> Options = {"--c"}) {
    const auto File = tmpFile("word.exe");
    const Bytes Data = build(P);
    std::ofstream Out(File, std::ios::binary);
    Out.write(reinterpret_cast<const char *>(Data.data()), Data.size());
    Out.close();
    EXPECT_TRUE(Out);
    Options.insert(Options.begin(), "ne");
    Options.push_back(File.string());
    return exec(ndBin(), Options);
  }

  void check(const std::string &Source) {
    const auto File = tmpFile("word.c");
    const auto Exe = tmpExecutable("check");
    std::ofstream(File) << Source;
    for (const char *Opt : {"-O0", "-O2"}) {
      SCOPED_TRACE(Opt);
      const auto Built =
          exec("clang", {"-std=c11", Opt, "-fno-strict-aliasing",
                         "-Werror=tautological-constant-out-of-range-compare",
                         "-Werror=constant-logical-operand",
                         "-Werror=logical-not-parentheses", File.string(), "-o",
                         Exe.string()});
      ASSERT_TRUE(Built.ok()) << Built.err << "\n" << Source;
      const auto Run = exec(Exe.string(), {});
      ASSERT_TRUE(Run.ok()) << Run.exitCode << Run.err << "\n" << Source;
    }
  }

  void refuse(const Program &P, const char *Why) {
    const auto R = runNE(P);
    EXPECT_EQ(R.exitCode, 1) << R.err;
    EXPECT_TRUE(R.out.empty()) << R.out;
    EXPECT_TRUE(R.errContains(Why)) << R.err;
  }

  void checkExports(const Program &P, const char *Main) {
    std::string Source;
    for (size_t I = 0; I < P.Entries.size(); ++I) {
      const auto R = runNE(P, {"--c", "--ordinal=" + std::to_string(I + 1)});
      ASSERT_TRUE(R.ok()) << I << R.err;
      Source += R.out;
    }
    check(Source + Main);
  }
};

TEST_F(X86NEWord, NearAndFarFramesNameTheRightWords) {
  Program P;
  P.Code = {
      0x55, 0x89, 0xE5,                   // push bp, mov bp,sp
      0x8B, 0x46, 0x04,                   // mov ax,[bp+4]
      0x3B, 0x46, 0x06, 0x73, 0x03,       // cmp ax,[bp+6], jae done
      0x8B, 0x46, 0x06, 0xC9, 0xC3,       // mov ax,[bp+6], leave, ret
      0x55, 0x8B, 0xEC,                   // far entry at 0010
      0x8B, 0x46, 0x06, 0x03, 0x46, 0x08, // mov ax,[bp+6], add ax,[bp+8]
      0x5D, 0xCA, 0x04, 0x00              // pop bp, retf 4
  };
  P.Entries.push_back({16, true});
  const auto Near = runNE(P);
  ASSERT_TRUE(Near.ok()) << Near.err;
  EXPECT_TRUE(Near.contains("ne_s1_0000(uint16_t sp_2, uint16_t sp_4)"))
      << Near.out;
  const auto Far = runNE(P, {"--c", "--ordinal=1"});
  ASSERT_TRUE(Far.ok()) << Far.err;
  EXPECT_TRUE(Far.contains("ne_s1_0010(uint16_t sp_4, uint16_t sp_6)"))
      << Far.out;
  EXPECT_TRUE(Far.contains("far return, popping 4 argument bytes"));
  check(Near.out + Far.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 119u + 173u);
        if (ne_s1_0000(x, y) != (x >= y ? x : y)) return 1;
        if (ne_s1_0010(x, y) != (uint16_t)(x + y)) return 2;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, DescriptorPrivilegeLeavesWordDecodingUnchanged) {
  Program P;
  P.Code = {0xB8, 0x34, 0x12, 0xC3};
  // Include the descriptor levels used by Windows and OS/2 modules.
  for (uint16_t Flags : {0x0C40, 0x0810, 0x0400, 0x1C70}) {
    SCOPED_TRACE(Flags);
    P.CodeFlags = Flags;
    const auto Source = runNE(P);
    ASSERT_TRUE(Source.ok()) << Source.err;
    check(Source.out + "int main(void) { return ne_s1_0000() != 0x1234; }\n");
  }
  for (uint16_t Flags : {0x0C42, 0x2C40, 0x4C40, 0x8C40}) {
    SCOPED_TRACE(Flags);
    P.CodeFlags = Flags;
    refuse(P, "no supported 16-bit code");
  }
}

TEST_F(X86NEWord, MarkedWindowsFramesPreserveTheSelectorAndStackWords) {
  Program P;
  P.Code = {0x1E, 0x58, 0x90,       // push ds, pop ax, nop
            0x45, 0x55, 0x89, 0xE5, // inc bp, push bp, mov bp,sp
            0x1E, 0x8E, 0xD8,       // push ds, mov ds,ax
            0x8B, 0x46, 6,          // mov ax,[bp+6]
            0x03, 0x46, 8,          // add ax,[bp+8]
            0x1F, 0x5D, 0x4D,       // pop ds, pop bp, dec bp
            0xCA, 4,    0};         // retf 4
  const auto Source = runNE(P);
  ASSERT_TRUE(Source.ok()) << Source.err;
  EXPECT_TRUE(Source.contains("ne_s1_0000(uint16_t sp_4, uint16_t sp_6)"))
      << Source.out;
  check(Source.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 119u + 7u);
        if (ne_s1_0000(x, y) != (uint16_t)(x + y)) return 1;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, BPMarksLeaveCarryIntactAndDSCopiesCanPrecedeByteWrites) {
  Program P;
  P.Code = {0x39, 0xD8, 0x45, 0x55, 0x89,
            0xE5,                          // cmp ax,bx, inc bp, build frame
            0x1E, 0x1F, 0xC9, 0x4D,        // push ds, pop ds, leave, dec bp
            0x11, 0xD8, 0xC3,              // adc ax,bx, ret
            0x1E, 0x58, 0x8E, 0xD8,        // push ds, pop ax, mov ds,ax
            0x88, 0xD8, 0x88, 0xDC, 0xC3}; // mov al,bl, mov ah,bl, ret
  P.Entries = {{0, true}, {13, true}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 117u + 3u);
        if (ne_s1_0000(x, y) != (uint16_t)(x + y + (x < y))) return 1;
        if (ne_s1_000d(x) != (x & 255u) * 257u) return 2;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, SelectorRestoresNeedTheOriginalWordOnEveryPath) {
  Program P;
  P.Code = {0x1E, 0x58, 0xC3};
  refuse(P, "depends on DS");
  P.Code = {0x1E, 0x58, 0x85, 0xC0, 0x74, 1, 0x43, 0x89, 0xD8, 0xC3};
  refuse(P, "depends on DS");
  P.Code = {0x53, 0x1F, 0x40, 0xC3};
  refuse(P, "restore DS");
  P.Code = {0x1E, 0x58, 0x39, 0xD9, 0x74, 2,   0x89,
            0xD8, 0x8E, 0xD8, 0x31, 0xC0, 0xC3};
  refuse(P, "restore DS");
  P.Code = {0xC8, 0, 0, 0, 0x1E, 0x88, 0x5E, 0xFF, 0x1F, 0x40, 0xC9, 0xC3};
  refuse(P, "restore DS");
  P.Code = {0x1E, 0x58, 0x40, 0x8E, 0xD8, 0x31, 0xC0, 0xC3};
  refuse(P, "restore DS");
  // The callee writes AH even though the caller discards AX after the
  // attempted selector restore.
  P.Code = {0x1E, 0x58, 0xE8, 5,    0,    0x8E, 0xD8,
            0x31, 0xC0, 0xC3, 0xB4, 0x12, 0xC3};
  refuse(P, "restore DS");
  // Moving SP back over the same address does not revive a saved selector.
  P.Code = {0x55, 0x89, 0xE5, 0x1E, 0x8D, 0x66, 0,
            0x8D, 0x66, 0xFE, 0x1F, 0x40, 0xC9, 0xC3};
  refuse(P, "before it is written");
  P.Code = {0x45, 0x55, 0x89, 0xE5, 0x40, 0xC9, 0xC3};
  refuse(P, "BP mark");
  P.Code = {0x45, 0x55, 0x89, 0xE5, 0xC9, 0x4D, 0x74, 1, 0x40, 0x40, 0xC3};
  refuse(P, "BP flag");
}

TEST_F(X86NEWord, PushingCSBeforeANearCallBuildsAFarReturnFrame) {
  Program P;
  P.Code = {0x53, 0x0E, 0xE8, 1,    0, 0xC3, // push bx, push cs, call read, ret
            0x45, 0x55, 0x89, 0xE5,          // read: inc bp, push bp, mov bp,sp
            0x8B, 0x46, 6,    0x40,          // mov ax,[bp+6], inc ax
            0xC9, 0x4D, 0xCA, 2,    0};      // leave, dec bp, retf 2
  const auto Source = runNE(P);
  ASSERT_TRUE(Source.ok()) << Source.err;
  EXPECT_TRUE(Source.contains("near return, popping 0 argument bytes"));
  check(Source.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x)
        if (ne_s1_0000(x) != (uint16_t)(x + 1)) return 1;
    return 0;
}
)C");
  P.Code[12] = 4;
  refuse(P, "saved state");
  P.Code[12] = 6;
  P.Code[16] = 0xC2;
  refuse(P, "near return");
  P.Code = {0x0E, 0x58, 0xC3};
  refuse(P, "push cs");
}

TEST_F(X86NEWord, SPRebasedFromBPLeavesFlagsAndLiveWordsAlone) {
  Program P;
  P.Code = {
      0x55, 0x89, 0xE5, 0x50, 0x53,  // push bp, mov bp,sp, push ax, push bx
      0x39, 0xD8, 0x8D, 0x66, 0xFE,  // cmp ax,bx, lea sp,[bp-2]
      0x58, 0x11, 0xD8, 0x5D, 0xC3}; // pop ax, adc ax,bx, pop bp, ret
  const auto Source = runNE(P);
  ASSERT_TRUE(Source.ok()) << Source.err;
  check(Source.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 129u + 311u);
        if (ne_s1_0000(x, y) != (uint16_t)(x + y + (x < y))) return 1;
    }
    return 0;
}
)C");
  P.Code[9] = 2;
  refuse(P, "SP from BP");
  P.Code[9] = 0xFF;
  refuse(P, "SP from BP");
  P.Code[9] = 0xFA;
  P.Code[13] = 0xC9; // leave can discard the other two words
  refuse(P, "before it is written");
  P.Code = {0xC8, 0, 0, 0, 0x8D, 0x62, 0, 0x40, 0xC9, 0xC3};
  refuse(P, "SP from BP");
}

TEST_F(X86NEWord, NearCallsBindEachReturnToItsCallerAndPrivateArguments) {
  Program P;
  P.Code = {0x53, 0xE8, 7,   0, // push bx, call twice
            0x50, 0xE8, 3,   0, // push ax, call twice
            0xCA, 4,    0,      // retf 4
            0xC8, 0,    0,   0, // twice: enter 0,0
            0x8B, 0x46, 4,      // mov ax,[bp+4]
            0xE8, 4,    0,      // call more
            0xC9, 0xC2, 2,   0, // leave, ret 2
            0x01, 0xD0, 0xC3};  // more: add ax,dx, ret
  const auto Source = runNE(P);
  ASSERT_TRUE(Source.ok()) << Source.err;
  EXPECT_TRUE(Source.contains("far return, popping 4 argument bytes"));
  EXPECT_TRUE(Source.contains("ne_s1_0000(uint16_t dx, uint16_t bx)"))
      << Source.out;
  check(Source.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 117u + 173u);
        if (ne_s1_0000(x, y) != (uint16_t)(y + x + x)) return 1;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, NearCallsShareFlagBytesAndLoopCarriedValues) {
  Program P;
  P.Code = {0x50, 0x39, 0xD8, 0xE8, 4,    0, // push ax, cmp ax,bx, call edit
            0x58, 0x11, 0xD8, 0xC3,          // pop ax, adc ax,bx, ret
            0x55, 0x89, 0xE5,                // edit: push bp, mov bp,sp
            0x88, 0x7E, 5,    0xF5,          // mov [bp+5],bh, cmc
            0xC9, 0xC3,                      // leave, ret
            0xB9, 3,    0,    0xE8, 3,    0, // mov cx,3, again: call inc
            0xE2, 0xFB, 0xC3, 0x40, 0xC3,  // loop again, ret, inc: inc ax, ret
            0xE8, 0,    0,    0x40, 0xC3}; // call next, next: inc ax, ret
  P.Entries = {{0, true}, {19, true}, {30, true}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 113u + 173u);
        unsigned w = (x & 255u) | (y & 65280u);
        if (ne_s1_0000(x, y) != (uint16_t)(w + y + (x >= y))) return 1;
        if (ne_s1_0013(x) != (uint16_t)(x + 3)) return 2;
        if (ne_s1_001e(x) != (uint16_t)(x + 2)) return 3;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, NearCallersCanRemoveArgumentsWithoutABPFrame) {
  Program P;
  P.Code = {0x53, 0xE8, 4,    0,    // push bx, call read
            0x83, 0xC4, 2,    0xC3, // add sp,2, ret
            0x55, 0x89, 0xE5,       // read: push bp, mov bp,sp
            0x8B, 0x46, 4,    0x40,
            0xC9, 0xC3}; // mov ax,[bp+4], inc ax, leave, ret
  const auto Source = runNE(P);
  ASSERT_TRUE(Source.ok()) << Source.err;
  check(Source.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x)
        if (ne_s1_0000(x) != (uint16_t)(x + 1)) return 1;
    return 0;
}
)C");
  P.Code[6] = 4;
  refuse(P, "frame adjustment");
  P.Code = {0xE8, 1, 0, 0xC3, 0x83, 0xC4, 2, 0x40, 0xC3};
  refuse(P, "frame adjustment");
}

TEST_F(X86NEWord, NearCallDepthCountsActiveSites) {
  Program P;
  const Bytes CallAndReturn{0xE8, 1, 0, 0xC3};
  for (size_t I = 0; I < neverd::limits::lift::kMaxNEWordCallDepth; ++I)
    P.Code.insert(P.Code.end(), CallAndReturn.begin(), CallAndReturn.end());
  P.Code.insert(P.Code.end(), {0x40, 0xC3});
  const auto Within = runNE(P);
  ASSERT_TRUE(Within.ok()) << Within.err;
  P.Code.insert(P.Code.begin(), CallAndReturn.begin(), CallAndReturn.end());
  refuse(P, "call depth limit");
}

TEST_F(X86NEWord, NearCallsPreserveFrameAndDefinednessChecks) {
  Program P;
  P.Code = {0xE8, 0xFD, 0xFF, 0xC3};
  refuse(P, "recursive near call");
  P.Code = {0xE8, 1, 0, 0xC3, 0x40, 0xCB};
  refuse(P, "far return");
  P.Code = {0xE8, 1, 0, 0xC3, 0x40, 0xC2, 2, 0};
  refuse(P, "caller");
  P.Code = {0x53, 0xE8, 2, 0, 0x58, 0xC3, 0xC2, 1, 0};
  refuse(P, "caller");
  P.Code = {0x53, 0xE8, 2, 0,    0x58, 0xC3, 0x39,
            0xD8, 0x74, 1, 0xC3, 0xC2, 2,    0};
  refuse(P, "disagree");
  P.Code = {0xE8, 1, 0, 0xC3, 0x58, 0xC3};
  refuse(P, "pop would read");
  P.Code = {0xE8, 1, 0, 0xC3, 0x53, 0xC3};
  refuse(P, "pushed words");
  P.Code = {0xE8, 1, 0, 0xC3, 0xC8, 0, 0, 0, 0x8A, 0x46, 3, 0xC9, 0xC3};
  refuse(P, "saved state");
  P.Code = {0xC8, 0, 0, 0, 0xE8, 2,    0, 0xC9, 0xC3,
            0xC8, 0, 0, 0, 0x89, 0x46, 4, 0xC9, 0xC3};
  refuse(P, "saved state");
  P.Code = {0xC8, 2, 0, 0, 0xE8, 2,    0, 0xC9, 0xC3,
            0xC8, 0, 0, 0, 0x8B, 0x46, 4, 0xC9, 0xC3};
  refuse(P, "before it is written");
  P.Code = {0xE8, 3, 0, 0x11, 0xD8, 0xC3, 0xC3};
  refuse(P, "incoming status flag");
  P.Code = {0xE8, 4, 0, 0x74, 1, 0x40, 0xC3, 0xF7, 0xE3, 0xC3};
  refuse(P, "undefined status flag");
  P.Code = {0xE8, 1, 0, 0xC3, 0xB0, 7, 0xC3};
  refuse(P, "leaves AX undefined");
}

TEST_F(X86NEWord, ImplicitSignExtensionsUseOnlyTheSpecifiedRegisterBits) {
  Program P;
  P.Code = {0x98, 0xC3,              // cbw, ret
            0x99, 0x89, 0xD0, 0xC3}; // cwd, mov ax,dx, ret
  P.Entries.push_back({2, true});
  const auto Byte = runNE(P);
  ASSERT_TRUE(Byte.ok()) << Byte.err;
  const auto Word = runNE(P, {"--c", "--ordinal=1"});
  ASSERT_TRUE(Word.ok()) << Word.err;
  check(Byte.out + Word.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        unsigned low = x & 255u;
        if (ne_s1_0000(x) != (low < 128 ? low : 0xff00u | low)) return 1;
        if (ne_s1_0002(x) != (x < 32768 ? 0 : 65535)) return 2;
    }
    return 0;
}
)C");
  P.Code = {0x66, 0x98, 0xC3};
  P.Entries.clear();
  refuse(P, "prefix");
}

TEST_F(X86NEWord, StackLocalsAndLoopCarriedWordsRemainDistinct) {
  Program P;
  P.Code = {
      0x55, 0x89, 0xE5, 0x83, 0xEC, 0x02, // allocate a private word
      0x8B, 0x46, 0x04, 0x89, 0x46, 0xFE, // save [bp+4] at [bp-2]
      0x03, 0x46, 0xFE, 0xC9, 0xC3,       // add that word, leave, ret
      0x31, 0xC0, 0x09, 0xC9, 0x74, 0x05, // xor ax,ax, or cx,cx, jz done
      0x03, 0xC1, 0x49, 0x75, 0xFB, 0xC3  // add ax,cx, dec cx, jnz loop, ret
  };
  P.Entries.push_back({17, true});
  const auto Local = runNE(P);
  ASSERT_TRUE(Local.ok()) << Local.err;
  const auto Loop = runNE(P, {"--c", "--ordinal=1"});
  ASSERT_TRUE(Loop.ok()) << Loop.err;
  EXPECT_TRUE(Loop.contains("ne_s1_0011(uint16_t cx)")) << Loop.out;
  check(Local.out + Loop.out + R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x)
        if (ne_s1_0000(x) != (uint16_t)(2*x)) return 1;
    for (unsigned x = 0; x <= 2048; ++x)
        if (ne_s1_0011(x) != (uint16_t)(x*(x+1)/2)) return 2;
    return ne_s1_0011(65535) != 32768;
}
)C");
}

TEST_F(X86NEWord, CountedBranchesUseCXAndPreserveTheComparison) {
  Program P;
  P.Code = {0x31, 0xC0, 0xE3, 0x03, 0x40, 0xE2, 0xFD, 0xC3,
            // xor ax,ax, cmp ax,bx, loope taken, mov ax,cx, ret
            0x31, 0xC0, 0x39, 0xD8, 0xE1, 0x03, 0x89, 0xC8, 0xC3, 0xB8, 0x12,
            0x34, 0xC3};
  P.Entries.push_back({8, true});
  const auto Loop = runNE(P);
  ASSERT_TRUE(Loop.ok()) << Loop.err;
  const auto WhileEqual = runNE(P, {"--c", "--ordinal=1"});
  ASSERT_TRUE(WhileEqual.ok()) << WhileEqual.err;
  check(Loop.out + WhileEqual.out + R"C(
int main(void) {
    const uint16_t counts[] = {0, 1, 2, 7, 127, 32768, 65535};
    for (unsigned i = 0; i < sizeof counts / sizeof *counts; ++i) {
        uint16_t n = counts[i], dec = (uint16_t)(n - 1);
        if (ne_s1_0000(n) != n) return 1;
        if (ne_s1_0008(n, 0) != (dec ? 0x3412 : 0)) return 2;
        if (ne_s1_0008(n, 1) != dec) return 3;
    }
    return 0;
}
)C");
  P.Code = {0x89, 0xD8, 0xE0, 0x01, 0x40, 0xC3};
  P.Entries.clear();
  refuse(P, "incoming status flag");
}

TEST_F(X86NEWord, OnlyTheRequestedEntryMaySupplyTheBody) {
  Program P;
  P.Code = {0xCD, 0x21, 0xB8, 0x34, 0x12, 0xCB};
  P.Entries = {{2, true}, {2, false}};
  refuse(P, "unsupported instruction int");
  const auto R = runNE(P, {"--c", "--ordinal=1"});
  ASSERT_TRUE(R.ok()) << R.err;
  EXPECT_TRUE(R.contains("ne_s1_0002(void)"));
  check(R.out + "int main(void) { return ne_s1_0002() != 0x1234; }\n");
  for (const auto &Options :
       std::vector<std::vector<std::string>>{{"--ordinal=1"},
                                             {"--c", "--ordinal=0"},
                                             {"--c", "--ordinal=2"},
                                             {"--c", "--ordinal=3"},
                                             {"--c", "--ordinal=65536"},
                                             {"--c", "--code"},
                                             {"--c", "--json"}}) {
    const auto Bad = runNE(P, Options);
    EXPECT_EQ(Bad.exitCode, 1);
    EXPECT_TRUE(Bad.out.empty()) << Bad.out;
    EXPECT_FALSE(Bad.err.empty());
  }
  EXPECT_TRUE(runNE(P, {"--code"}).contains("retf"));
}

TEST_F(X86NEWord, CarryBorrowAndBothHalvesOfProducts) {
  Program P;
  P.Code = {
      0xF8, 0xF5, 0x11, 0xD8, 0x83,
      0xD0, 0,    0xC3,             // clc, cmc, adc ax,bx, adc ax,0
      0x39, 0xD8, 0x19, 0xC0, 0xC3, // cmp ax,bx, sbb ax,ax
      0xF7, 0xE3, 0x89, 0xD0, 0xC3, // mul bx, mov ax,dx
      0xF7, 0xEB, 0x31, 0xD0, 0xC3, // imul bx, xor ax,dx
      0x6B, 0xC3, 0xFD, 0x71, 0x01,
      0x40, 0xC3, // imul ax,bx,-3, jno done, inc ax
      0x0F, 0xAF, 0xC3, 0x19, 0xDB,
      0x01, 0xD8, 0xC3 // imul ax,bx, sbb bx,bx, add ax,bx
  };
  P.Entries = {{0}, {8}, {13}, {18}, {23}, {30}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 119u + 173u);
        unsigned sum = x + y + 1;
        int sx = x < 32768 ? (int)x : (int)x - 65536;
        int sy = y < 32768 ? (int)y : (int)y - 65536;
        uint32_t product = (uint32_t)(sx * sy);
        int overflow = sx * sy < -32768 || sx * sy > 32767;
        if (ne_s1_0000(x, y) != (uint16_t)(sum + (sum >> 16))) return 1;
        if (ne_s1_0008(x, y) != (x < y ? 65535 : 0)) return 2;
        if (ne_s1_000d(x, y) != (x * y >> 16)) return 3;
        if (ne_s1_0012(x, y) != (uint16_t)(product ^ (product >> 16))) return 4;
        if (ne_s1_0017(y) != (uint16_t)(-3*sy + (-3*sy < -32768 || -3*sy > 32767))) return 5;
        if (ne_s1_001e(x, y) != (uint16_t)(product - overflow)) return 6;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, ShiftsAndRotatesReadOnlyTheFlagsTheyNeed) {
  Program P;
  P.Code = {
      0xD1, 0xE0, 0x71, 0x01, 0x40, 0xC3, // shl ax,1, jno done, inc ax
      0xC1, 0xF8, 0x0F, 0xC3,             // sar ax,15
      0xF9, 0xD1, 0xD8, 0xD1, 0xD3, 0x31, 0xD8,
      0xC3, // stc, rcr ax,1, rcl bx,1, xor ax,bx
      0xC1, 0xC0, 7,    0xC1, 0xC8, 3,    0xC3, // rol ax,7, ror ax,3
      0x0F, 0xA4, 0xD8, 5,    0xC3,             // shld ax,bx,5
      0x0F, 0xAC, 0xD8, 16,   0xC3,             // shrd ax,bx,16
      0x55, 0x89, 0xE5, 0x83, 0xEC, 2,    0x89,
      0x46, 0xFE,                               // save ax in a local
      0xC1, 0x6E, 0xFE, 4,    0xD1, 0x56, 0xFE, // shr [bp-2],4, rcl [bp-2],1
      0x8B, 0x46, 0xFE, 0xC9, 0xC3              // return the local
  };
  P.Entries = {{0}, {6}, {10}, {18}, {25}, {30}, {35}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 379u + 17u);
        unsigned overflow = ((x >> 15) ^ (x >> 14)) & 1;
        if (ne_s1_0000(x) != (uint16_t)(2*x + overflow)) return 1;
        if (ne_s1_0006(x) != (x < 32768 ? 0 : 65535)) return 2;
        if (ne_s1_000a(x, y) != (uint16_t)((32768 | x >> 1) ^ (2*y + (x & 1)))) return 3;
        if (ne_s1_0012(x) != (uint16_t)((x << 4) | (x >> 12))) return 4;
        if (ne_s1_0019(x, y) != (uint16_t)((x << 5) | (y >> 11))) return 5;
        if (ne_s1_001e(x, y) != y) return 6;
        if (ne_s1_0023(x) != x >> 3) return 7;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, PushesAndBPRelativeAccessesNameTheSameWords) {
  Program P;
  P.Code = {
      // Add the word pushed before BP to the near argument.
      0x53,
      0x55,
      0x89,
      0xE5,
      0x8B,
      0x46,
      0x06,
      0x03,
      0x46,
      0x02,
      0xC9,
      0x5B,
      0xC3,
      // Copy a far argument through a push and a pop into a local.
      0x56,
      0xC8,
      0x02,
      0x00,
      0x00,
      0xFF,
      0x76,
      0x08,
      0x8F,
      0x46,
      0xFE,
      0x8B,
      0x46,
      0xFE,
      0x03,
      0x46,
      0x02,
      0xC9,
      0x5E,
      0xCA,
      0x02,
      0x00,
      // Update the saved BX via [bp-2] and pop both words.
      0x55,
      0x89,
      0xE5,
      0x53,
      0x83,
      0xEC,
      0x02,
      0x89,
      0x46,
      0xFC,
      0x01,
      0x46,
      0xFE,
      0x58,
      0x5A,
      0x01,
      0xD0,
      0x5D,
      0xC3,
      // Keep the carry from CMP across ENTER, PUSH, POP and LEAVE.
      0x39,
      0xD8,
      0xC8,
      0x00,
      0x00,
      0x00,
      0x6A,
      0xFE,
      0x58,
      0xC9,
      0x83,
      0xD0,
      0x00,
      0xC3,
      // Join two paths with one live word from BX or CX.
      0x85,
      0xC0,
      0x74,
      0x03,
      0x53,
      0xEB,
      0x01,
      0x51,
      0x58,
      0xC3,
      // Write the pre-frame word via [bp+2] and pop it into AX.
      0x53,
      0xC8,
      0x00,
      0x00,
      0x00,
      0x01,
      0x46,
      0x02,
      0xC9,
      0x58,
      0xC3,
  };
  P.Entries = {{0}, {13}, {35}, {54}, {68}, {78}};
  const auto Near = runNE(P);
  ASSERT_TRUE(Near.ok()) << Near.err;
  EXPECT_TRUE(Near.contains("ne_s1_0000(uint16_t bx, uint16_t sp_2)"))
      << Near.out;
  const auto Far = runNE(P, {"--c", "--ordinal=2"});
  ASSERT_TRUE(Far.ok()) << Far.err;
  EXPECT_TRUE(Far.contains("ne_s1_000d(uint16_t si, uint16_t sp_4)"))
      << Far.out;
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 37u + 71u);
        if (ne_s1_0000(x, y) != (uint16_t)(x + y)) return 1;
        if (ne_s1_000d(x, y) != (uint16_t)(x + y)) return 2;
        if (ne_s1_0023(x, y) != (uint16_t)(2*x + y)) return 3;
        if (ne_s1_0036(x, y) != 65534u + (x < y)) return 4;
        if (ne_s1_0044(x, x + 1, y) != (x ? y : 1)) return 5;
        if (ne_s1_004e(x, y) != (uint16_t)(x + y)) return 6;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, SavesDoNotAddUnusedArgumentsOrHideInvalidReads) {
  Program P;
  P.Code = {0x53, 0x56, 0xC8, 0,   0, 0, // push bx, push si, enter 0,0
            0x8B, 0x46, 8,               // mov ax,[bp+8]
            0xC9, 0x5E, 0x5B, 0xC3};     // leave, pop si, pop bx, ret
  const auto Saved = runNE(P);
  ASSERT_TRUE(Saved.ok()) << Saved.err;
  EXPECT_TRUE(Saved.contains("ne_s1_0000(uint16_t sp_2)")) << Saved.out;
  check(Saved.out + "int main(void) { return ne_s1_0000(42) != 42; }\n");

  P.Code = {0xC8, 2, 0, 0, 0x5B, 0x31, 0xC0, 0xC9, 0xC3};
  refuse(P, "before it is written");
  P.Code = {0x11, 0xDB, 0x31, 0xC0, 0xC3}; // adc bx,bx, xor ax,ax, ret
  refuse(P, "incoming status flag");
}

TEST_F(X86NEWord, ByteRegistersShareOneWordWithoutInventingTheOtherByte) {
  Program P;
  P.Code = {
      // Establish AX with two independent writes.
      0xB0,
      0x34,
      0xB4,
      0x12,
      0xC3,
      // Exchange AL with AH.
      0x86,
      0xC4,
      0xC3,
      // Move BH into AL and clear AH.
      0x88,
      0xF8,
      0x30,
      0xE4,
      0xC3,
      // Sign-extend the moved byte with CBW.
      0x88,
      0xF8,
      0x98,
      0xC3,
      // MOVSX reads AH before replacing AX.
      0x0F,
      0xBE,
      0xC4,
      0xC3,
      // Zero-extend BH.
      0x0F,
      0xB6,
      0xC7,
      0xC3,
      // MUL writes both bytes of AX.
      0xF6,
      0xE3,
      0xC3,
      // IMUL reads AL and BH.
      0xF6,
      0xEF,
      0xC3,
      // Add BL to 255 and carry into AH plus BH.
      0xB0,
      0xFF,
      0x00,
      0xD8,
      0x10,
      0xFC,
      0xC3,
      // Both predecessors write AL before AH is cleared.
      0x84,
      0xC0,
      0x74,
      0x04,
      0xB0,
      0x01,
      0xEB,
      0x02,
      0xB0,
      0x02,
      0xB4,
      0x00,
      0xC3,
      // Shift AL and add its carry to AH.
      0xB4,
      0x00,
      0xD0,
      0xE0,
      0x80,
      0xD4,
      0x00,
      0xC3,
  };
  P.Entries = {{0}, {5}, {8}, {13}, {17}, {21}, {25}, {28}, {31}, {38}, {51}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 119u + 173u);
        uint16_t swap = (uint16_t)((x << 8) | (x >> 8));
        int hiX = (int)(x >> 8) - (x >= 32768 ? 256 : 0);
        int hiY = (int)(y >> 8) - (y >= 32768 ? 256 : 0);
        int loX = (int)(x & 255) - ((x & 128) ? 256 : 0);
        if (ne_s1_0000() != 0x1234) return 1;
        if (ne_s1_0005(x) != swap) return 2;
        if (ne_s1_0008(y) != (y >> 8)) return 3;
        if (ne_s1_000d(y) != (uint16_t)hiY) return 4;
        if (ne_s1_0011(x) != (uint16_t)hiX) return 5;
        if (ne_s1_0015(y) != (y >> 8)) return 6;
        if (ne_s1_0019(x, y) != (x & 255) * (y & 255)) return 7;
        if (ne_s1_001c(x, y) != (uint16_t)(loX * hiY)) return 8;
        if (ne_s1_001f(x, y) != (uint16_t)((x | 255) + y)) return 9;
        if (ne_s1_0026(x) != ((x & 255) ? 1 : 2)) return 10;
        if (ne_s1_0033(x) != 2*(x & 255)) return 11;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, LocalAndArgumentBytesUseLittleEndianWordOffsets) {
  Program P;
  P.Code = {
      // Store the two bytes in reverse order and read a word.
      0xC8,
      0x02,
      0x00,
      0x00,
      0x88,
      0x46,
      0xFF,
      0x88,
      0x66,
      0xFE,
      0x8B,
      0x46,
      0xFE,
      0xC9,
      0xC3,
      // Read only the high byte of the first argument.
      0x55,
      0x8B,
      0xEC,
      0x0F,
      0xBE,
      0x46,
      0x05,
      0x5D,
      0xC3,
      // Read both bytes from one argument.
      0x55,
      0x8B,
      0xEC,
      0x8A,
      0x66,
      0x04,
      0x8A,
      0x46,
      0x05,
      0x5D,
      0xC3,
      // Replace the high byte of a local word.
      0xC8,
      0x02,
      0x00,
      0x00,
      0x89,
      0x46,
      0xFE,
      0x88,
      0x5E,
      0xFF,
      0x8B,
      0x46,
      0xFE,
      0xC9,
      0xC3,
      // Overwrite the low byte of a pushed word with BH.
      0x55,
      0x89,
      0xE5,
      0x50,
      0x88,
      0x7E,
      0xFE,
      0x58,
      0x5D,
      0xC3,
      // Increment a byte in memory before sign extension.
      0xC8,
      0x02,
      0x00,
      0x00,
      0x88,
      0x46,
      0xFE,
      0x80,
      0x46,
      0xFE,
      0x01,
      0x0F,
      0xBE,
      0x46,
      0xFE,
      0xC9,
      0xC3,
      // Read a high byte after the far return address.
      0x55,
      0x8B,
      0xEC,
      0x0F,
      0xB6,
      0x46,
      0x07,
      0x5D,
      0xCB,
  };
  P.Entries = {{0}, {15}, {24}, {35}, {50}, {60}, {77}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 119u + 173u);
        uint16_t swap = (uint16_t)((x << 8) | (x >> 8));
        int hiX = (int)(x >> 8) - (x >= 32768 ? 256 : 0);
        int incX = (int)((x + 1) & 255) - (((x + 1) & 128) ? 256 : 0);
        if (ne_s1_0000(x) != swap) return 1;
        if (ne_s1_000f(x) != (uint16_t)hiX) return 2;
        if (ne_s1_0018(x) != swap) return 3;
        if (ne_s1_0023(x, y) != (uint16_t)((y << 8) | (x & 255))) return 4;
        if (ne_s1_0032(x, y) != ((x & 0xff00) | (y >> 8))) return 5;
        if (ne_s1_003c(x) != (uint16_t)incX) return 6;
        if (ne_s1_004d(x) != (x >> 8)) return 7;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, ConditionsAndStatusBytePreserveTheOtherRegisterBytes) {
  Program P;
  P.Code = {
      // Write unsigned and signed comparisons into AL and AH.
      0x39,
      0xD8,
      0x0F,
      0x92,
      0xC0,
      0x0F,
      0x9C,
      0xC4,
      0xC3,
      // Store the two conditions in adjacent local bytes.
      0xC8,
      0x02,
      0x00,
      0x00,
      0x39,
      0xD8,
      0x0F,
      0x92,
      0x46,
      0xFE,
      0x0F,
      0x9C,
      0x46,
      0xFF,
      0x8B,
      0x46,
      0xFE,
      0xC9,
      0xC3,
      // CMOVB selects the larger unsigned word.
      0x89,
      0xC8,
      0x39,
      0xD8,
      0x0F,
      0x42,
      0xC3,
      0xC3,
      // CMOVL reads the second argument and performs a signed comparison.
      0x55,
      0x8B,
      0xEC,
      0x8B,
      0x46,
      0x04,
      0x3B,
      0x46,
      0x06,
      0x0F,
      0x4C,
      0x46,
      0x06,
      0xC9,
      0xC3,
      // LAHF packs the arithmetic flags after addition.
      0x01,
      0xD8,
      0x9F,
      0xC3,
      // SAHF supplies carry from bit zero of AH.
      0x89,
      0xD8,
      0x9E,
      0x83,
      0xD0,
      0x00,
      0xC3,
      // Restore flags from AH before a borrow.
      0x39,
      0xD8,
      0x9F,
      0x9E,
      0x19,
      0xC0,
      0xC3,
  };
  P.Entries = {{0}, {9}, {28}, {36}, {51}, {55}, {62}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 119u + 173u);
        int sx = (int)x - (x >= 32768 ? 65536 : 0);
        int sy = (int)y - (y >= 32768 ? 65536 : 0);
        unsigned pair = (x < y) | ((sx < sy) << 8);
        unsigned sum = x + y;
        unsigned parity = 1;
        for (unsigned i = 0; i < 8; ++i) parity ^= (sum >> i) & 1;
        unsigned flags = 2 | (sum >> 16) | (parity << 2) |
                         ((x ^ y ^ sum) & 16) | ((uint16_t)sum == 0 ? 64 : 0) |
                         ((sum >> 8) & 128);
        if (ne_s1_0000(x, y) != pair) return 1;
        if (ne_s1_0009(x, y) != pair) return 2;
        if (ne_s1_001c(x, y) != (x < y ? y : x)) return 3;
        if (ne_s1_0024(x, y) != (sx < sy ? y : x)) return 4;
        if (ne_s1_0033(x, y) != ((flags << 8) | (sum & 255))) return 5;
        if (ne_s1_0037(y) != (uint16_t)(y + ((y >> 8) & 1))) return 6;
        if (ne_s1_003e(x, y) != (x < y ? 65535 : 0)) return 7;
    }
    return 0;
}
)C");
}

TEST_F(X86NEWord, ByteConditionsRemainZeroOrOneInArithmeticAndFlagTests) {
  Program P;
  P.Code = {
      0x39, 0xD8, 0x0F, 0x94, 0xC0,       // cmp ax,bx / sete al
      0xFE, 0xC0, 0x0F, 0x94, 0xC4, 0xC3, // inc al / sete ah / ret
      0x39, 0xD8, 0x0F, 0x90, 0xC0,       // cmp ax,bx / seto al
      0x3C, 0xFF, 0x0F, 0x94, 0xC4, 0xC3, // cmp al,255 / sete ah / ret
      0x39, 0xD8, 0x0F, 0x9C, 0xC0,       // cmp ax,bx / setl al
      0x3C, 0xFF, 0x0F, 0x95, 0xC4, 0xC3, // cmp al,255 / setne ah / ret
      0x29, 0xC0, 0xF9, 0x9F, 0x9E,       // sub ax,ax / stc / lahf / sahf
      0x0F, 0x96, 0xC0, 0xC3,             // setbe al / ret
  };
  P.Entries = {{0}, {11}, {22}, {33}};
  checkExports(P, R"C(
int main(void) {
    for (unsigned x = 0; x < 65536; ++x) {
        uint16_t y = (uint16_t)(x * 119u + 173u);
        int sx = (int)x - (x >= 32768 ? 65536 : 0);
        int sy = (int)y - (y >= 32768 ? 65536 : 0);
        int diff = sx - sy;
        if (ne_s1_0000(x, y) != 1 + (x == y)) return 1;
        if (ne_s1_0000(x, x) != 2) return 2;
        if (ne_s1_000b(x, y) != (diff < -32768 || diff > 32767)) return 3;
        if (ne_s1_0016(x, y) != 256 + (sx < sy)) return 4;
    }
    return ne_s1_0021() == 0x4701 ? 0 : 5;
}
)C");
}

TEST_F(X86NEWord, EveryPathNeedsAnOrdinaryFrameAndDefinedValues) {
  struct Example {
    Bytes Code;
    const char *Reason;
  };
  const Example Cases[] = {
      {{0x40, 0x74, 0x01, 0xC3, 0xCB}, "return paths disagree"},
      {{0x40, 0x74, 0x01, 0xC3, 0xC2, 0x04, 0}, "return paths disagree"},
      {{0x55, 0x40, 0xC3}, "BP frame"},
      {{0x58, 0xC3}, "return frame"},
      {{0x50, 0x40, 0xC3}, "pushed words"},
      {{0x53, 0x58, 0xC2, 0xFC, 0xFF}, "stack wraparound"},
      {{0x54, 0x58, 0xC3}, "BP-relative"},
      {{0x53, 0x5C, 0x40, 0xC3}, "BP-relative"},
      {{0x85, 0xC0, 0x74, 1, 0x53, 0x58, 0xC3}, "frame"},
      {{0x55, 0x89, 0xE5, 0x58, 0xC9, 0xC3}, "saved BP"},
      {{0x53, 0x55, 0x89, 0xE5, 0x8B, 0x46, 6, 0x5D, 0x5B, 0xCB},
       "return frame"},
      {{0x55, 0x89, 0xE5, 0x53, 0x8F, 0x46, 4, 0x40, 0xC9, 0xC3},
       "private local"},
      {{0xC8, 0, 0, 1, 0x40, 0xC9, 0xC3}, "ENTER"},
      {{0xC8, 1, 0, 0, 0x40, 0xC9, 0xC3}, "ENTER"},
      {{0xC8, 2, 0, 0, 0x58, 0xC9, 0xC3}, "before it is written"},
      {{0x55, 0x89, 0xE5, 0x83, 0xEC, 2,    0x89, 0x46, 0xFE, 0x83,
        0xC4, 2,    0x83, 0xEC, 2,    0x8B, 0x46, 0xFE, 0xC9, 0xC3},
       "before it is written"},
      {{0x55, 0x89, 0xE5, 0x53, 0x5B, 0x83, 0xEC, 2, 0x58, 0xC9, 0xC3},
       "before it is written"},
      {{0x85, 0xDB, 0x74, 0x01, 0x55, 0x40, 0xC3}, "BP frame"},
      {{0x55, 0x8B, 0xEC, 0x8B, 0x46, 0x04, 0x5D, 0xCB}, "return frame"},
      {{0x55, 0x8B, 0xEC, 0x89, 0x46, 0x04, 0x40, 0x5D, 0xC3}, "private local"},
      {{0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x02, 0x85, 0xDB, 0x74, 0x03, 0x89, 0x46,
        0xFE, 0x8B, 0x46, 0xFE, 0xC9, 0xC3},
       "before it is written"},
      {{0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x02, 0x74, 0x01, 0x40, 0x40, 0xC9, 0xC3},
       "stack adjustment"},
      {{0x85, 0xDB, 0x74, 0x01, 0x40, 0xC3}, "leaves AX undefined"},
      {{0xB0, 0x33, 0xC3}, "leaves AX undefined"},
      {{0xB4, 0x55, 0xC3}, "leaves AX undefined"},
      {{0x39, 0xD8, 0x88, 0xD8, 0x84, 0xFC, 0xC3}, "leaves AX undefined"},
      {{0x39, 0xD8, 0x88, 0xD8, 0x38, 0xFC, 0xC3}, "leaves AX undefined"},
      {{0x80, 0xF8, 0, 0x75, 2, 0xB0, 3, 0xB4, 0, 0xC3}, "leaves AX undefined"},
      {{0xC8, 2, 0, 0, 0x88, 0x46, 0xFF, 0x8B, 0x46, 0xFE, 0xC9, 0xC3},
       "before it is written"},
      {{0xC8, 2, 0, 0, 0x88, 0x46, 0xFE, 0x0F, 0xB6, 0x46, 0xFF, 0xC9, 0xC3},
       "before it is written"},
      {{0x55, 0x8B, 0xEC, 0x8A, 0x46, 1, 0x98, 0xC9, 0xC3}, "saved state"},
      {{0x55, 0x8B, 0xEC, 0x8A, 0x46, 5, 0x98, 0xC9, 0xCB}, "return frame"},
      {{0x55, 0x8B, 0xEC, 0x88, 0x46, 5, 0x40, 0xC9, 0xC3}, "private local"},
      {{0xB4, 1, 0xC0, 0xE0, 8, 0x19, 0xC0, 0xC3}, "undefined status flag"},
      {{0xC0, 0xE0, 9, 0x98, 0xC3}, "shift count"},
      {{0x0F, 0x94, 0xC0, 0x98, 0xC3}, "incoming status flag"},
      {{0x39, 0xD8, 0x0F, 0x92, 0xC0, 0xC3}, "leaves AX undefined"},
      {{0x39, 0xD8, 0x0F, 0x42, 0xC3, 0xC3}, "leaves AX undefined"},
      {{0x9E, 0x0F, 0x90, 0xC0, 0x98, 0xC3}, "incoming status flag"},
      {{0x31, 0xC0, 0x9F, 0xC3}, "undefined status flag"},
      {{0x39, 0xD8, 0x85, 0xC9, 0x9F, 0xB0, 3, 0xC3}, "undefined status flag"},
      {{0xF7, 0xE3, 0x0F, 0x94, 0xC0, 0xC3}, "undefined status flag"},
      {{0xC1, 0xE0, 2, 0x0F, 0x90, 0xC4, 0xC3}, "undefined status flag"},
      {{0xC8, 2, 0, 0, 0x39, 0xDB, 0x0F, 0x45, 0x46, 0xFE, 0xC9, 0xC3},
       "before it is written"},
      {{0x40, 0x72, 0x01, 0x48, 0xC3}, "incoming status flag"},
      {{0x11, 0xD8, 0xC3}, "incoming status flag"},
      {{0xF5, 0x40, 0xC3}, "incoming status flag"},
      {{0x55, 0x89, 0xE5, 0x83, 0xEC, 2, 0x11, 0xD8, 0xC9, 0xC3},
       "stack adjustment"},
      {{0x31, 0xDB, 0xF7, 0xE3, 0x74, 1, 0x40, 0xC3}, "undefined status flag"},
      {{0x0F, 0xAF, 0xC3, 0x78, 1, 0x40, 0xC3}, "undefined status flag"},
      {{0xC1, 0xE0, 2, 0x70, 1, 0x40, 0xC3}, "undefined status flag"},
      {{0xC1, 0xE8, 16, 0x40, 0x19, 0xC0, 0xC3}, "undefined status flag"},
      {{0xF9, 0xC1, 0xD0, 2, 0x70, 1, 0x40, 0xC3}, "undefined status flag"},
      {{0x0F, 0xAC, 0xD8, 17, 0xC3}, "shift count"},
      {{0xD3, 0xE0, 0xC3}, "shift count"},
      {{0xC1, 0xE0, 0, 0xC3}, "shift count"},
      {{0x40, 0xC2, 0xFF, 0xFF}, "stack wraparound"},
      {{0xEB, 0xFE}, "no reachable ordinary return"},
      {{0x8B, 0x07, 0xC3}, "BP-relative"},
      {{0xF3, 0xB8, 0, 0, 0xC3}, "prefix"},
      {{0x66, 0xB8, 1, 2, 3, 4, 0xC3}, "prefix"},
      {{0xFF, 0xE3}, "unresolved transfer"},
      {{0xFF, 0xD0, 0xC3}, "unresolved transfer"},
      {{0xB8, 0x33, 0, 0xEB, 0xFC}, "unambiguous instruction"}};
  for (const Example &Case : Cases) {
    SCOPED_TRACE(Case.Reason);
    Program P;
    P.Code = Case.Code;
    refuse(P, Case.Reason);
  }
  Program P;
  P.Code = {0xB8, 0, 0, 0xC3};
  P.Relocations = {{5, 4, 1, 1, 0}};
  refuse(P, "needs a relocation");
  P.Start = 1;
  P.Code.insert(P.Code.begin(), 0);
  P.Relocations.front().At = 0;
  refuse(P, "ambiguous relocation");
}

} // namespace

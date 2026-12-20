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
      const auto Built = exec("clang", {"-std=c11", Opt, "-fno-strict-aliasing",
                                        File.string(), "-o", Exe.string()});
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

TEST_F(X86NEWord, EveryPathNeedsAnOrdinaryFrameAndDefinedValues) {
  struct Example {
    Bytes Code;
    const char *Reason;
  };
  const Example Cases[] = {
      {{0x40, 0x74, 0x01, 0xC3, 0xCB}, "return paths disagree"},
      {{0x40, 0x74, 0x01, 0xC3, 0xC2, 0x04, 0}, "return paths disagree"},
      {{0x55, 0x40, 0xC3}, "BP frame"},
      {{0x85, 0xDB, 0x74, 0x01, 0x55, 0x40, 0xC3}, "BP frame"},
      {{0x55, 0x8B, 0xEC, 0x8B, 0x46, 0x04, 0x5D, 0xCB}, "return frame"},
      {{0x55, 0x8B, 0xEC, 0x89, 0x46, 0x04, 0x40, 0x5D, 0xC3}, "private local"},
      {{0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x02, 0x85, 0xDB, 0x74, 0x03, 0x89, 0x46,
        0xFE, 0x8B, 0x46, 0xFE, 0xC9, 0xC3},
       "before it is written"},
      {{0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x02, 0x74, 0x01, 0x40, 0x40, 0xC9, 0xC3},
       "stack adjustment"},
      {{0x85, 0xDB, 0x74, 0x01, 0x40, 0xC3}, "leaves AX undefined"},
      {{0x40, 0x72, 0x01, 0x48, 0xC3}, "incoming status flag"},
      {{0x40, 0xC2, 0xFF, 0xFF}, "stack wraparound"},
      {{0xEB, 0xFE}, "no reachable ordinary return"},
      {{0x8B, 0x07, 0xC3}, "BP-relative"},
      {{0xF3, 0xB8, 0, 0, 0xC3}, "prefix"},
      {{0x66, 0xB8, 1, 2, 3, 4, 0xC3}, "prefix"},
      {{0xFF, 0xE3}, "unresolved transfer"},
      {{0xE8, 0, 0, 0x40, 0xC3}, "unsupported instruction"},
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

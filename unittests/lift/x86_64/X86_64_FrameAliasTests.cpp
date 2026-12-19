//===- X86_64_FrameAliasTests.cpp - Frame addresses in HighC --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A variable that holds one address in the frame prints as that address; one
// whose value changes does not.  Each kernel is decompiled to HighC and run on
// the host against its own C.
//
//===----------------------------------------------------------------------===//

#include "HighCHostExecution.h"

class X86_64_FrameAlias : public HighCHostExecutionTest {
protected:
  std::string generatedC() {
    std::ifstream Input(tmpFile("decompiled_high.c"));
    EXPECT_TRUE(Input.good());
    return {std::istreambuf_iterator<char>(Input),
            std::istreambuf_iterator<char>()};
  }
};

// The search for a sparse table's level steps a row pointer through the
// frame, and the address past it is taken in the same loop.  That address
// changes with the row, though the row starts at a fixed place, so the
// reads after the loop go through it rather than the first row past it.
TEST_F(X86_64_FrameAlias, AnAddressDerivedFromAnAdvancingOneIsNoFixedSlot) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
static const unsigned char rq[16] = {37, 12, 58, 4,  29, 61, 7,  44,
                                     18, 53, 2,  40, 25, 9,  49, 31};
int rmqsparse(int a) {
  unsigned s = (unsigned)a, out = 0;
  for (int it = 0; it < 128; it++) {
    s = s * 1103515245u + 12345u;
    unsigned acc = s;
    unsigned sp[5][16];
    for (int i = 0; i < 16; i++)
      sp[0][i] = ((unsigned)rq[i] ^ ((s >> (i & 7)) & 3u)) & 63u;
    for (int k = 1; k < 5; k++) {
      int len = 1 << k;
      for (int i = 0; i + len <= 16; i++) {
        unsigned x = sp[k - 1][i], y = sp[k - 1][i + (len >> 1)];
        sp[k][i] = x < y ? x : y;
      }
    }
    for (int q = 0; q < 8; q++) {
      unsigned l = (s >> (q & 7)) & 7u, w = ((s >> q) & 7u) + 1u,
               r = l + w - 1u;
      if (r > 15u)
        r = 15u;
      unsigned len = r - l + 1u;
      int k = 0;
      while ((1u << (k + 1)) <= len)
        k++;
      unsigned x = sp[k][l], y = sp[k][r - (1u << k) + 1u];
      unsigned mn = x < y ? x : y;
      acc = acc * 131u + mn + (unsigned)k + len;
    }
    out = out * 1311u + acc;
  }
  return (int)out;
}
)C",
                            "rmqsparse", {"rmqsparse", "rq"},
                            {0x2E, 0, 1, -1, 12345});
}

// The record is one object in the original frame. A load of its size field
// must not split off a second scalar and shorten the buffer passed to fstat.
TEST_F(X86_64_FrameAlias, AnOutputRecordAndItsFieldsShareFrameStorage) {
  for (const char *Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level);
    KernelOptimization = Level;
    expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
#include <sys/stat.h>
int read_record(int fd) {
  struct stat status;
  if (fstat(fd, &status))
    return -7;
  return status.st_size == 0 ? 41 : 13;
}
)C",
                              "read_record", {"read_record"}, {-1, 0, 1, 2});
    if (IsSkipped() || HasFatalFailure())
      return;
    const std::string Source = generatedC();
    const auto Body = Source.find("read_record(");
    ASSERT_NE(Body, std::string::npos) << Source;
    EXPECT_NE(Source.find("struct stat ", Body), std::string::npos) << Source;
    EXPECT_NE(Source.find(".st_size", Body), std::string::npos) << Source;
    EXPECT_EQ(Source.find("(void*)&stack_storage.", Body), std::string::npos)
        << Source;
    EXPECT_EQ(Source.find("typedef struct stat stat;"), std::string::npos)
        << Source;
  }
}

// Successive objects may touch. A nested member must use its enclosing
// record's offset, with no overlap into the following object.
TEST_F(X86_64_FrameAlias, AdjacentOutputRecordsKeepTheirOwnMembers) {
  KernelOptimization = "-O0";
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
#include <sys/stat.h>
int adjacent_records(int fd) {
  struct stat a, b;
  if (fstat(fd, &a) || fstat(fd, &b))
    return -7;
  return a.st_size == b.st_size && a.st_mtim.tv_nsec < 1000000000;
}
)C",
                            "adjacent_records", {"adjacent_records"},
                            {-1, 0, 1, 2});
  if (IsSkipped() || HasFatalFailure())
    return;
  const std::string Source = generatedC();
  const auto Body = Source.find("adjacent_records(");
  ASSERT_NE(Body, std::string::npos) << Source;
  const auto First = Source.find("struct stat ", Body);
  ASSERT_NE(First, std::string::npos) << Source;
  EXPECT_NE(Source.find("struct stat ", First + 1), std::string::npos)
      << Source;
  EXPECT_NE(Source.find(".st_mtim.tv_nsec", Body), std::string::npos) << Source;
}

// Only part of st_size is read. Treating it as the whole member would
// change the width of the load and, on a big-endian target, its value.
TEST_F(X86_64_FrameAlias, APartialFieldDoesNotClaimARecord) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
#include <sys/stat.h>
int partial_record(int fd) {
  struct stat status;
  if (fstat(fd, &status))
    return -7;
  unsigned short half;
  __builtin_memcpy(&half, &status.st_size, sizeof(half));
  return half;
}
)C",
                            "partial_record", {"partial_record"},
                            {-1, 0, 1, 2});
  if (IsSkipped() || HasFatalFailure())
    return;
  const std::string Source = generatedC();
  EXPECT_EQ(Source.find(".st_size"), std::string::npos) << Source;
}

// Both loads have field widths and offsets that could fit struct stat,
// but the second call writes a different object at that same address.
TEST_F(X86_64_FrameAlias, ReusingAnAddressForDifferentRecordsKeepsItsBytes) {
  expectHighCRunsLikeSource({"-target", "x86_64-linux-gnu"}, R"C(
#include <sys/stat.h>
#include <time.h>
int reused_record(int fd) {
  union { struct stat status; struct timespec ts; } u;
  if (fstat(fd, &u.status))
    return -7;
  int flag = u.status.st_size != 0;
  if (clock_gettime(CLOCK_MONOTONIC, &u.ts))
    return -3;
  return flag + (u.ts.tv_nsec < 0);
}
)C",
                            "reused_record", {"reused_record"}, {-1, 0, 1, 2});
  if (IsSkipped() || HasFatalFailure())
    return;
  const std::string Source = generatedC();
  EXPECT_EQ(Source.find(".st_size"), std::string::npos) << Source;
  EXPECT_EQ(Source.find(".st_ino"), std::string::npos) << Source;
  EXPECT_EQ(Source.find(".tv_nsec"), std::string::npos) << Source;
}

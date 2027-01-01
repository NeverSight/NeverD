//===- LLVMCNonHeaderRegionTests.cpp - Internal scalar loop exits ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "gtest/gtest.h"

#include "neverd/backend/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"

namespace {
void replaceAll(std::string &Text, llvm::StringRef From, llvm::StringRef To) {
  for (size_t At = 0; (At = Text.find(From.str(), At)) != std::string::npos;) {
    Text.replace(At, From.size(), To.str());
    At += To.size();
  }
}

/// Where \p Source defines the function whose header starts with \p Header:
/// the header's line that opens its body.  A whole module declares each
/// definition before the bodies (DefinitionDeclarations), which a unit of
/// one function leaves out.
size_t definitionAt(llvm::StringRef Source, llvm::StringRef Header) {
  for (size_t At = Source.find(Header); At != llvm::StringRef::npos;
       At = Source.find(Header, At + 1)) {
    const size_t End = Source.find('\n', At);
    if (Source.slice(At, End).rtrim().ends_with("{"))
      return At;
  }
  return llvm::StringRef::npos;
}

std::string emit(const std::string &IR,
                 const neverd::BinaryImage *Image = nullptr,
                 neverd::DebugContext *Debug = nullptr) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto M = llvm::parseAssemblyString(IR, Error, Context);
  if (!M) {
    ADD_FAILURE() << Error.getMessage().str();
    return {};
  }
  if (Debug)
    neverd::rewrite_source::setOriginalVA(*M->getFunction("exercise"), 0x1000);
  EXPECT_FALSE(llvm::verifyModule(*M, &llvm::errs()));
  auto Text = [&] {
    std::string S;
    llvm::raw_string_ostream OS(S);
    M->print(OS, nullptr);
    return S;
  };
  const auto Before = Text();
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  Options.Image = Image;
  std::string Whole, Selected;
  llvm::raw_string_ostream Out(Whole), SelectedOut(Selected);
  EXPECT_TRUE(neverd::LLVMCEmitter().emit(*M, Out, Options, Debug, Image));
  EXPECT_TRUE(neverd::LLVMCEmitter().emit(*M, SelectedOut, Options, Debug,
                                          Image, M->getFunction("exercise")));
  auto At = definitionAt(Whole, " exercise("),
       SelectedAt = definitionAt(Selected, " exercise(");
  EXPECT_NE(At, std::string::npos);
  EXPECT_NE(SelectedAt, std::string::npos);
  if (At != std::string::npos && SelectedAt != std::string::npos)
    EXPECT_EQ(Whole.substr(At), Selected.substr(SelectedAt));
  EXPECT_EQ(Before, Text());
  return Whole;
}

void runOracle(const std::string &IR, const std::string &C,
               const std::string &Harness) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  auto Found = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(bool(Found));
  const std::string Compiler = *Found;
#endif
  llvm::SmallString<128> Paths[5];
  std::vector<std::unique_ptr<llvm::FileRemover>> Cleanup;
  const char *Suffixes[] = {"ll", "c", "c", "exe", "err"};
  for (unsigned I = 0; I < 5; ++I) {
    ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-internal-loop-exit",
                                                    Suffixes[I], Paths[I]));
    Cleanup.push_back(std::make_unique<llvm::FileRemover>(Paths[I]));
  }
  const std::string *Contents[] = {&IR, &C, &Harness};
  for (unsigned I = 0; I < 3; ++I) {
    std::error_code Error;
    llvm::raw_fd_ostream Out(Paths[I], Error);
    ASSERT_FALSE(Error);
    Out << *Contents[I];
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, Paths[4].str()};
  for (unsigned Input = 0; Input < 2; ++Input) {
    for (const char *Level : {"-O0", "-O2"}) {
      SCOPED_TRACE(Input);
      SCOPED_TRACE(Level);
      llvm::SmallVector<llvm::StringRef, 16> Args{Compiler,
                                                  "-std=c11",
                                                  Level,
                                                  "-Werror=uninitialized",
                                                  "-Werror=return-type",
                                                  Paths[Input],
                                                  Paths[2],
                                                  "-o",
                                                  Paths[3]};
      if (Input) {
        Args.push_back("-fsanitize=undefined");
        Args.push_back("-fsanitize-trap=all");
      }
      std::string Error;
      auto Built = llvm::sys::ExecuteAndWait(Compiler, Args, std::nullopt,
                                             Redirects, 30, 0, &Error);
      auto Errors = llvm::MemoryBuffer::getFile(Paths[4]);
      ASSERT_EQ(Built, 0) << Error
                          << (Errors ? (*Errors)->getBuffer().str() : "")
                          << '\n'
                          << C;
      auto Ran = llvm::sys::ExecuteAndWait(Paths[3], {Paths[3]}, std::nullopt,
                                           Redirects, 30, 0, &Error);
      ASSERT_EQ(Ran, 0) << Error << '\n' << C;
    }
  }
}

// The independent oracle records every observer call, including its value.
// Native LLVM and emitted C must both match the high-level loop and trace.
std::string harness(llvm::StringRef Body, bool Wide = false) {
  return std::string(R"(
#include <stdint.h>
static uint64_t trace, expected_trace;
static uint32_t calls, expected_calls;
static void record(uint64_t *t, uint32_t tag, uint32_t value) {
  *t = (*t ^ ((uint64_t)tag << 32) ^ value) * UINT64_C(1099511628211);
}
void observe(uint32_t tag, uint32_t value) { record(&trace,tag,value); ++calls; }
static void expect(uint32_t tag, uint32_t value) {
  record(&expected_trace,tag,value); ++expected_calls;
}
extern )") +
         (Wide ? "uint64_t" : "uint32_t") + R"( exercise(uint32_t,uint32_t);
int main(void) {
  uint32_t random=0x1379bdfu;
  for (unsigned n=0; n<256; ++n) {
    for (unsigned sample=0; sample<32; ++sample) {
      random=random*1664525u+1013904223u;
      uint32_t seed=sample==0?0:sample==1?UINT32_MAX:random;
      trace=expected_trace=UINT64_C(1469598103934665603);
      calls=expected_calls=0;
      uint64_t expected;
)" + Body.str() +
         R"(
      uint64_t actual=exercise(seed,n);
      if (actual!=expected || trace!=expected_trace || calls!=expected_calls)
        return 1;
    }
  }
  return 0;
})";
}

constexpr char TailCopies[] = R"(
declare void @observe(i32, i32)
define i64 @exercise(i32 %seed, i32 %n) {
entry:
 %bound = and i32 %n, 7
 %initial.b = xor i32 %seed, 165
 %empty = icmp eq i32 %bound, 0
 br i1 %empty, label %exit, label %head
head:
 %i = phi i32 [0, %entry], [%next, %latch]
 %a = phi i32 [%seed, %entry], [%b, %latch]
 %b = phi i32 [%initial.b, %entry], [%a, %latch]
 call void @observe(i32 1, i32 %a)
 br label %body
body:
 call void @observe(i32 2, i32 %b)
 %next = add i32 %i, 1
 %done = icmp eq i32 %next, %bound
 br i1 %done, label %exit, label %latch
latch:
 call void @observe(i32 3, i32 %next)
 br label %head
exit:
 %out.a = phi i32 [%seed, %entry], [%b, %body]
 %out.b = phi i32 [%initial.b, %entry], [%a, %body]
 call void @observe(i32 4, i32 %out.a)
 call void @observe(i32 5, i32 %out.b)
 %lo = zext i32 %out.a to i64
 %hi = zext i32 %out.b to i64
 %shift = shl i64 %hi, 32
 %result = or i64 %lo, %shift
 ret i64 %result
})";

TEST(LLVMCInternalExitRegions, ExitAndBackedgeCopiesRetainParallelValues) {
  for (bool Invert : {false, true}) {
    std::string IR = TailCopies;
    if (Invert) {
      replaceAll(IR, "icmp eq i32 %next, %bound", "icmp ne i32 %next, %bound");
      replaceAll(IR, "br i1 %done, label %exit, label %latch",
                 "br i1 %done, label %latch, label %exit");
    }
    const auto C = emit(IR);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_NE(C.find("break;"), std::string::npos) << C;
    runOracle(IR, C,
              harness(R"(
      uint32_t a=seed,b=seed^165u,bound=n&7u;
      for (unsigned i=0; i<bound; ++i) {
        expect(1,a); expect(2,b);
        uint32_t old=a; a=b; b=old;
        if (i+1<bound) expect(3,i+1);
      }
      expect(4,a); expect(5,b);
      expected=(uint64_t)a|((uint64_t)b<<32);
)",
                      true));
  }
}

std::string nested(bool OuterTail, bool InnerTail) {
  std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
 %rows = and i32 %n, 3
 %shift = lshr i32 %n, 2
 %cols = and i32 %shift, 3
 %empty = icmp eq i32 %rows, 0
 br i1 %empty, label %exit, label %outer
outer:
 %row = phi i32 [0, %entry], [%next.row, %outer.latch]
 %state = phi i32 [%seed, %entry], [%updated, %outer.latch]
 call void @observe(i32 1, i32 %state)
 $OUTER_HEAD
setup:
 %start = xor i32 %state, %row
 $INNER_ENTRY
inner:
 %col = phi i32 [0, %setup], [%next.col, %inner.latch]
 %value = phi i32 [%start, %setup], [%sum, %inner.latch]
 call void @observe(i32 2, i32 %value)
 $INNER_HEAD
inner.body:
 %offset = add i32 %row, 13
 %sum = add i32 %value, %offset
 %next.col = add i32 %col, 1
 call void @observe(i32 3, i32 %sum)
 $INNER_TEST
inner.latch:
 call void @observe(i32 4, i32 %next.col)
 br label %inner
after.inner:
 $INNER_RESULT
 %updated = xor i32 %inner.result, %state
 call void @observe(i32 5, i32 %updated)
 %next.row = add i32 %row, 1
 $OUTER_TEST
outer.latch:
 call void @observe(i32 6, i32 %next.row)
 br label %outer
exit:
 $RESULT
 call void @observe(i32 7, i32 %out)
 ret i32 %out
})";
  replaceAll(IR, "$OUTER_HEAD",
             OuterTail ? "br label %setup"
                       : "%outer.more = icmp ult i32 %row, %rows\n"
                         " br i1 %outer.more, label %setup, label %exit");
  replaceAll(IR, "$INNER_ENTRY",
             InnerTail ? "%inner.empty = icmp eq i32 %cols, 0\n"
                         " br i1 %inner.empty, label %after.inner, label %inner"
                       : "br label %inner");
  replaceAll(IR, "$INNER_HEAD",
             InnerTail
                 ? "br label %inner.body"
                 : "%inner.more = icmp ult i32 %col, %cols\n"
                   " br i1 %inner.more, label %inner.body, label %after.inner");
  replaceAll(IR, "$INNER_TEST",
             InnerTail
                 ? "%inner.done = icmp eq i32 %next.col, %cols\n"
                   " br i1 %inner.done, label %after.inner, label %inner.latch"
                 : "br label %inner.latch");
  replaceAll(
      IR, "$INNER_RESULT",
      InnerTail
          ? "%inner.result = phi i32 [%start, %setup], [%sum, %inner.body]"
          : "%inner.result = phi i32 [%value, %inner]");
  replaceAll(IR, "$OUTER_TEST",
             OuterTail ? "%outer.done = icmp eq i32 %next.row, %rows\n"
                         " br i1 %outer.done, label %exit, label %outer.latch"
                       : "br label %outer.latch");
  replaceAll(IR, "$RESULT",
             OuterTail
                 ? "%out = phi i32 [%seed, %entry], [%updated, %after.inner]"
                 : "%out = phi i32 [%seed, %entry], [%state, %outer]");
  return IR;
}

TEST(LLVMCInternalExitRegions,
     NestedHeaderAndInternalExitsKeepEveryObservation) {
  for (bool OuterTail : {false, true}) {
    for (bool InnerTail : {false, true}) {
      SCOPED_TRACE(OuterTail);
      SCOPED_TRACE(InnerTail);
      auto IR = nested(OuterTail, InnerTail);
      const auto C = emit(IR);
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      auto Body = std::string("      const int outer_tail=") +
                  (OuterTail ? "1" : "0") +
                  ",inner_tail=" + (InnerTail ? "1" : "0") + ";\n" + R"(
      uint32_t state=seed, rows=n&3u, cols=(n>>2)&3u;
      if (rows) for (unsigned row=0;;++row) {
        expect(1,state);
        if (!outer_tail && row==rows) break;
        uint32_t value=state^row;
        if (!inner_tail || cols) for (unsigned col=0;;++col) {
          expect(2,value);
          if (!inner_tail && col==cols) break;
          value+=row+13u; expect(3,value);
          if (inner_tail && col+1==cols) break;
          expect(4,col+1);
        }
        state=value^state; expect(5,state);
        if (outer_tail && row+1==rows) break;
        expect(6,row+1);
      }
      expect(7,state); expected=state;
)";
      runOracle(IR, C, harness(Body));
    }
  }
}

constexpr char MultipleExits[] = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
 %bound = and i32 %n, 7
 %bit = and i32 %seed, 1
 %odd = icmp ne i32 %bit, 0
 br label %head
head:
 %i = phi i32 [0, %entry], [%next, %latch]
 %v = phi i32 [%seed, %entry], [%sum, %latch]
 call void @observe(i32 1, i32 %v)
 %more = icmp ult i32 %i, %bound
 br i1 %more, label %body, label %exit
body:
 %sum = add i32 %v, 5
 call void @observe(i32 2, i32 %sum)
 %one = icmp eq i32 %i, 1
 %early = and i1 %odd, %one
 br i1 %early, label %exit, label %latch
latch:
 %next = add i32 %i, 1
 br label %head
exit:
 %out = phi i32 [%v, %head], [%sum, %body]
 call void @observe(i32 3, i32 %out)
 ret i32 %out
})";

TEST(LLVMCInternalExitRegions, SharedDestinationRetainsDistinctExitValues) {
  const auto C = emit(MultipleExits);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  runOracle(MultipleExits, C, harness(R"(
      uint32_t v=seed;
      for (unsigned i=0;;++i) {
        expect(1,v);
        if (i==(n&7u)) break;
        v+=5u; expect(2,v);
        if ((seed&1u) && i==1) break;
      }
      expect(3,v); expected=v;
)"));
}

TEST(LLVMCInternalExitRegions,
     HeaderAndBodyExitsKeepDistinctUncoalescedValues) {
  for (bool HeaderWork : {false, true}) {
    for (bool Invert : {false, true}) {
      SCOPED_TRACE(HeaderWork);
      SCOPED_TRACE(Invert);
      std::string IR = MultipleExits;
      // Keep the header's exit value distinct from the carried value. PHI
      // coalescing must not hide an incorrectly repeated header-edge copy.
      replaceAll(IR, "[%v, %head], [%sum, %body]",
                 "[%seed, %head], [%sum, %body]");
      if (!HeaderWork)
        replaceAll(IR, " call void @observe(i32 1, i32 %v)\n", "");
      if (Invert) {
        replaceAll(IR, "icmp ult i32 %i, %bound", "icmp uge i32 %i, %bound");
        replaceAll(IR, "br i1 %more, label %body, label %exit",
                   "br i1 %more, label %exit, label %body");
      }
      const auto C = emit(IR);
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      std::string Body = R"(
      uint32_t v=seed;
      for (unsigned i=0;;++i) {
        HEADER_OBSERVER
        if (i==(n&7u)) { v=seed; break; }
        v+=5u; expect(2,v);
        if ((seed&1u) && i==1) break;
      }
      expect(3,v); expected=v;
)";
      replaceAll(Body, "HEADER_OBSERVER", HeaderWork ? "expect(1,v);" : "");
      runOracle(IR, C, harness(Body));
    }
  }
}

TEST(LLVMCInternalExitRegions, FinalIterationReloadRetainsValueAndPointer) {
  const std::string IR = R"(
declare void @advance(ptr)
define i32 @exercise(ptr %words, i32 %limit) {
entry:
 %other = getelementptr [4 x i32], ptr %words, i64 0, i64 1
 %saved = getelementptr [4 x i32], ptr %words, i64 0, i64 2
 br label %head
head:
 %i = phi i32 [0, %entry], [%next, %body]
 %before = load i32, ptr %words
 %ready = icmp ne i32 %before, 0
 br i1 %ready, label %exit, label %body
body:
 call void @advance(ptr %words)
 %next = add i32 %i, 1
 %done = icmp uge i32 %next, %limit
 br i1 %done, label %reload, label %head
reload:
 %after = load i32, ptr %words
 br label %exit
exit:
 %value = phi i32 [%before, %head], [%after, %reload]
 %destination = phi ptr [%words, %head], [%other, %reload]
 store i32 %value, ptr %saved
 %marked = xor i32 %value, 90
 store i32 %marked, ptr %destination
 ret i32 %value
})";
  const auto C = emit(IR);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  runOracle(IR, C, R"(
#include <stdint.h>
#include <string.h>
uint32_t words[4];
static uint32_t calls, arrival, payload;
void advance(void *storage) {
  uint32_t *p=storage;
  ++calls;
  if (calls==arrival) p[0]=payload;
}
extern uint32_t exercise(void *,uint32_t);
int main(void) {
  const uint32_t values[]={1,0x80000000u,UINT32_MAX};
  for (unsigned limit=1;limit<=8;++limit)
    for (arrival=0;arrival<=10;++arrival)
      for (unsigned v=0;v<3;++v) {
        payload=values[v]; calls=0;
        words[0]=arrival==0?payload:0;
        words[1]=0x12345678u; words[2]=0x87654321u; words[3]=0xabcdef01u;
        uint32_t expected[4]; memcpy(expected,words,sizeof words);
        unsigned count=0, destination=0;
        while (!expected[0]) {
          ++count;
          if (count==arrival) expected[0]=payload;
          if (count>=limit) { destination=1; break; }
        }
        uint32_t result=expected[0];
        expected[2]=result; expected[destination]=result^90u;
        if (exercise(words,limit)!=result || calls!=count ||
            memcmp(words,expected,sizeof words)) return 1;
      }
  return 0;
})");
}

TEST(LLVMCInternalExitRegions, EarlyContinuationRetainsCompleteFallback) {
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
 %bits = and i32 %n, 3
 %bound = add i32 %bits, 1
 br label %head
head:
 %i = phi i32 [0, %entry], [%next, %latch]
 call void @observe(i32 1, i32 %i)
 %bit = and i32 %i, 1
 %skip = icmp ne i32 %bit, 0
 br i1 %skip, label %latch, label %test
test:
 %done = icmp uge i32 %i, %bound
 br i1 %done, label %exit, label %latch
latch:
 call void @observe(i32 2, i32 %i)
 %next = add i32 %i, 1
 br label %head
exit:
 %result = add i32 %i, %seed
 ret i32 %result
})";
  const auto C = emit(IR);
  EXPECT_NE(C.find("goto "), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      unsigned i=0;
      for (;;++i) {
        expect(1,i);
        if (!(i&1u) && i>=(n&3u)+1u) break;
        expect(2,i);
      }
      expected=(uint32_t)(seed+i);
)"));
}

TEST(LLVMCInternalExitRegions, FailedLaterRegionPublishesNoPartialStructure) {
  std::string IR = MultipleExits;
  // Two effectful exit destinations still require the complete fallback.
  replaceAll(IR, "br i1 %early, label %exit, label %latch",
             "br i1 %early, label %early.exit, label %latch");
  replaceAll(IR, "exit:\n %out", R"(early.exit:
 call void @observe(i32 3, i32 %sum)
 ret i32 %sum
exit:
 %out)");
  replaceAll(IR, "[%v, %head], [%sum, %body]", "[%v, %head]");
  replaceAll(IR, "%entry", "%prefix.end");
  replaceAll(IR, "entry:\n", R"(entry:
 br label %prefix
prefix:
 %j = phi i32 [0, %entry], [%jn, %prefix.body]
 %again = icmp ult i32 %j, 2
 br i1 %again, label %prefix.body, label %prefix.end
prefix.body:
 call void @observe(i32 11, i32 %j)
 %jn = add i32 %j, 1
 br label %prefix
prefix.end:
)");
  const auto C = emit(IR);
  EXPECT_NE(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(C.find("while ("), std::string::npos) << C;
  EXPECT_EQ(C.find("for ("), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      expect(11,0); expect(11,1);
      uint32_t v=seed;
      for (unsigned i=0;;++i) {
        expect(1,v);
        if (i==(n&7u)) break;
        v+=5u; expect(2,v);
        if ((seed&1u) && i==1) break;
      }
      expect(3,v); expected=v;
)"));
}

TEST(LLVMCImageRegions, AHeaderExitCanBeTheLoopCondition) {
  // A switch and two entries to the exit exercise image regions rather
  // than the dedicated counted-loop writer. The header has no work.
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  switch i32 %seed, label %head [ i32 0, label %done
                                  i32 -1, label %skip ]
head:
  %i = phi i32 [0, %entry], [%next, %work]
  %run = icmp ult i32 %i, %n
  br i1 %run, label %work, label %done
work:
  call void @observe(i32 1, i32 %i)
  %next = add i32 %i, 1
  br label %head
done:
  call void @observe(i32 2, i32 %n)
  br label %exit
skip:
  br label %exit
exit:
  %result = phi i32 [%seed, %skip], [%n, %done]
  ret i32 %result
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  const auto Head = C.find("while (");
  ASSERT_NE(Head, std::string::npos) << C;
  EXPECT_EQ(C.find("while (1)"), std::string::npos) << C;
  // The switch still needs breaks. Its case must reach the first
  // observation without testing another break inside the loop.
  EXPECT_LT(C.find("observe(1,", Head), C.find("break;", Head)) << C;
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      if (seed == UINT32_MAX) {
        expected = seed;
      } else {
        if (seed)
          for (uint32_t i = 0; i < n; ++i) expect(1, i);
        expect(2, n);
        expected = n;
      }
)"));
}

TEST(LLVMCImageRegions, GuardAnImmediateResultButKeepTheWorkOnItsOwnPath) {
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %q=icmp ne i32 %seed,0
  br i1 %q, label %done, label %work
done:
  ret i32 %n
work:
  call void @observe(i32 1,i32 %seed)
  ret i32 0
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_NE(C.find(") return n;"), std::string::npos) << C;
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  std::string WideIR = IR;
  const std::string Name(96, 'x');
  replaceAll(WideIR, "%n", "%" + Name);
  const auto Wide = emit(WideIR, &Image);
  EXPECT_NE(Wide.find(") {\n        return " + Name + ";"), std::string::npos)
      << Wide;
  runOracle(IR, C, harness(R"(
    if (!seed) expect(1,seed);
    expected=seed?n:0;
)"));

  std::string SwitchIR = IR;
  replaceAll(SwitchIR, "work:\n  call", R"(work:
  switch i32 %n, label %slow [ i32 1, label %fast
                                i32 4, label %fast ]
fast:
  call void @observe(i32 2,i32 %n)
  ret i32 1
slow:
  call)");
  const auto Branch = emit(SwitchIR, &Image);
  EXPECT_NE(Branch.find("switch ("), std::string::npos) << Branch;
  EXPECT_NE(Branch.find(") return n;"), std::string::npos) << Branch;
  EXPECT_EQ(Branch.find("goto "), std::string::npos) << Branch;
  runOracle(SwitchIR, Branch, harness(R"(
    if (seed) expected=n;
    else if (n==1 || n==4) {
      expect(2,n);
      expected=1;
    } else {
      expect(1,seed);
      expected=0;
    }
)"));
}

TEST(LLVMCImageRegions, ShortBreaksStayBesideTheirConditions) {
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  switch i32 %seed, label %head [ i32 0, label %done
                                  i32 -1, label %skip ]
head:
  %i = phi i32 [0, %entry], [%next, %work]
  call void @observe(i32 1, i32 %i)
  %run = icmp ult i32 %i, %n
  br i1 %run, label %test, label %done
test:
  call void @observe(i32 2, i32 %i)
  %stop = icmp eq i32 %i, 3
  br i1 %stop, label %done, label %work
work:
  call void @observe(i32 3, i32 %i)
  %next = add i32 %i, 1
  br label %head
done:
  call void @observe(i32 4, i32 %n)
  br label %exit
skip:
  br label %exit
exit:
  %result = phi i32 [%seed, %skip], [%n, %done]
  ret i32 %result
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_NE(C.find(") break;"), std::string::npos) << C;
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  std::string WideIR = IR;
  const std::string LongName(96, 'x');
  replaceAll(WideIR, "%n", "%" + LongName);
  const auto Wide = emit(WideIR, &Image);
  EXPECT_NE(Wide.find(LongName + ") {"), std::string::npos) << Wide;
  EXPECT_NE(Wide.find(") break;"), std::string::npos) << Wide;
  runOracle(IR, C, harness(R"(
    if (seed == UINT32_MAX) {
      expected = seed;
    } else {
      if (seed) {
        for (uint32_t i = 0;; ++i) {
          expect(1, i);
          if (i >= n) break;
          expect(2, i);
          if (i == 3) break;
          expect(3, i);
        }
      }
      expect(4, n);
      expected = n;
    }
)"));
}

TEST(LLVMCImageRegions, ACoalescedLoopCarryNeedsNoEmptyArm) {
  // The direct path from head to latch keeps the previous sum. After PHI
  // coalescing there is nothing to print on that edge, in either polarity.
  for (bool First : {true, false}) {
    std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  br label %head
head:
  %i = phi i32 [0, %entry], [%next, %latch]
  %sum = phi i32 [%seed, %entry], [%out, %latch]
  %low = and i32 %i, 3
  %skip = icmp eq i32 %low, 0
  br i1 %skip, label %latch, label %work
work:
  %added = add i32 %sum, %i
  call void @observe(i32 1, i32 %added)
  br label %latch
latch:
  %out = phi i32 [%sum, %head], [%added, %work]
  %next = add i32 %i, 1
  %more = icmp ult i32 %next, %n
  br i1 %more, label %head, label %exit
exit:
  ret i32 %out
})";
    if (!First) {
      replaceAll(IR, "icmp eq i32 %low", "icmp ne i32 %low");
      replaceAll(IR, "label %latch, label %work", "label %work, label %latch");
    }
    neverd::BinaryImage Image;
    const auto C = emit(IR, &Image);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_EQ(C.find("else {"), std::string::npos) << C;
    EXPECT_EQ(C.find("if (!(!("), std::string::npos) << C;
    EXPECT_EQ(llvm::StringRef(C).count("return "), 1u) << C;
    runOracle(IR, C, harness(R"(
      uint32_t sum = seed, i = 0;
      do {
        if (i & 3) {
          sum += i;
          expect(1, sum);
        }
      } while (++i < n);
      expected = sum;
    )"));
  }
}

TEST(LLVMCImageRegions, SplitCarryAndExitChainHaveNoEmptyArm) {
  // The bypass keeps the live sum but assigns a different value to a
  // dead cycle. Only the live transfers can require an arm in the C text.
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  br label %head
head:
  %i = phi i32 [0, %entry], [%next, %repeat]
  %sum = phi i32 [%seed, %entry], [%out, %repeat]
  %unused = phi i32 [%n, %entry], [%carry, %repeat]
  %low = and i32 %i, 3
  %skip = icmp eq i32 %low, 1
  br i1 %skip, label %bypass, label %work
bypass:
  br label %check
work:
  %added = add i32 %sum, %i
  call void @observe(i32 1, i32 %added)
  br label %check
check:
  %out = phi i32 [%sum, %bypass], [%added, %work]
  %carry = phi i32 [42, %bypass], [%unused, %work]
  %next = add i32 %i, 1
  %more = icmp ult i32 %next, %n
  br i1 %more, label %limit, label %finish
limit:
  call void @observe(i32 2, i32 %next)
  %ok = icmp ult i32 %next, 17
  br i1 %ok, label %repeat, label %finish
repeat:
  call void @observe(i32 3, i32 %out)
  br label %head
finish:
  call void @observe(i32 4, i32 %out)
  ret i32 %out
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(C.find("else {"), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      uint32_t sum = seed;
      for (uint32_t i = 0;;) {
        if ((i & 3) != 1) { sum += i; expect(1, sum); }
        if (++i >= n) break;
        expect(2, i);
        if (i >= 17) break;
        expect(3, sum);
      }
      expect(4, sum); expected = sum;
  )"));
}

TEST(LLVMCImageRegions, DeadLoopPhisDoNotCreateASpuriousAlternative) {
  // The switch takes the image path. Only the call is conditional: the
  // cycle of PHIs has no observable use, even across the split edge.
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  br label %head
head:
  %i = phi i32 [%n, %entry], [%next, %latch]
  %unused = phi i32 [%seed, %entry], [%carry, %latch]
  %low = and i32 %i, 3
  %skip = icmp eq i32 %low, 1
  br i1 %skip, label %bypass, label %work
bypass:
  br label %latch
work:
  call void @observe(i32 1, i32 %i)
  br label %latch
latch:
  %carry = phi i32 [%unused, %bypass], [%i, %work]
  %next = lshr i32 %i, 1
  switch i32 %i, label %head [i32 0, label %done
                             i32 1, label %done]
done:
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(C.find("else {"), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      for (uint32_t i = n;; i >>= 1) {
        if ((i & 3) != 1) expect(1, i);
        if (i <= 1) break;
      }
      expected = seed;
  )"));
}

// Both incoming tests should still navigate to the surviving condition.
void checkAddresses(const std::string &IR, const neverd::BinaryImage &Image,
                    llvm::ArrayRef<llvm::StringRef> Blocks,
                    unsigned Instructions, llvm::StringRef Text, unsigned Lines,
                    bool Expected = true, llvm::StringRef Named = {},
                    neverd::DebugContext *Debug = nullptr) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto M = llvm::parseAssemblyString(IR, Error, Context);
  ASSERT_TRUE(M);
  auto *F = M->getFunction("exercise");
  if (Debug)
    neverd::rewrite_source::setOriginalVA(*F, 0x1000);
  neverd::LLVMSourceMap Sources;
  Sources.Functions[0x1000] = F;
  for (auto &BB : *F)
    if (llvm::is_contained(Blocks, BB.getName()))
      for (auto &I : BB)
        if (!llvm::isa<llvm::CallInst>(I) &&
            (Named.empty() || I.getName() == Named))
          Sources.Observations.push_back(
              {0x1000, {0x1010 + 4 * Sources.Observations.size(), 0}, &I});
  ASSERT_EQ(Sources.Observations.size(), Instructions);
  neverd::CEmitterOptions Options;
  Options.PreserveLLVMFunctionTypes = true;
  Options.Image = &Image;
  Options.LLVMSources = &Sources;
  std::string Plain, Mapped;
  llvm::raw_string_ostream Out(Plain), MappedOut(Mapped);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*M, Out, Options, Debug, &Image));
  neverd::CSourceMap Map;
  Options.SourceMap = &Map;
  ASSERT_TRUE(
      neverd::LLVMCEmitter().emit(*M, MappedOut, Options, Debug, &Image));
  EXPECT_EQ(Plain, Mapped);
  const llvm::StringRef Source(Mapped);
  unsigned Count = 0;
  for (auto At = Source.find(Text); At != llvm::StringRef::npos;
       At = Source.find(Text, At + Text.size())) {
    const auto Begin = Mapped.rfind('\n', At) + 1;
    const auto End = Mapped.find('\n', At);
    for (unsigned I = 0; I < Instructions; ++I) {
      const auto Address = 0x1010 + 4 * I;
      bool Found = false;
      for (const auto &Anchor : Map.Anchors)
        if (Anchor.Span.Begin < End && Anchor.Span.End > Begin)
          for (const auto &Occ : Anchor.Occurrences)
            Found |= Occ.Address == Address;
      EXPECT_EQ(Found, Expected)
          << Address << ": " << Mapped.substr(Begin, End - Begin);
    }
    ++Count;
  }
  EXPECT_EQ(Count, Lines) << Mapped;
}

TEST(LLVMCImageRegions, SharedBitTestsFollowTheSelectedCalls) {
  const std::string Template = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %first = icmp ult i32 %n, 40
  br i1 %first, label %skip, label %visit
skip:
  %a = and i32 %seed, 4
  %test.a = icmp eq i32 %a, 0
  br i1 %test.a, label %next, label %record
visit:
  call void @observe(i32 1, i32 %n)
  %b = and i32 %seed, MASK
  %test.b = icmp eq i32 %b, 0
  br i1 %test.b, label %next, label %record
next:
  %c = and i32 %seed, 8
  %test.c = icmp eq i32 %c, 0
  br i1 %test.c, label %done, label %last
record:
  call void @observe(i32 2, i32 %seed)
  %d = and i32 %seed, 8
  %test.d = icmp eq i32 %d, 0
  br i1 %test.d, label %done, label %last
last:
  call void @observe(i32 3, i32 %n)
  br label %done
done:
  PHI
  call void @observe(i32 4, i32 RESULT)
  ret i32 RESULT
})";
  neverd::BinaryImage Image;
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    // First share both tests, then vary one operand, then require
    // different transfers into the last PHI.
    const unsigned Mask = Mode == 1 ? 1 : 4;
    const bool Copies = Mode == 2;
    SCOPED_TRACE(Copies);
    SCOPED_TRACE(Mask);
    auto IR = Template;
    replaceAll(IR, "MASK", std::to_string(Mask));
    replaceAll(
        IR, "PHI",
        Copies ? "%v = phi i32 [ %n, %last ], [ %seed, %next ], [ 7, %record ]"
               : "");
    replaceAll(IR, "RESULT", Copies ? "%v" : "%seed");
    const auto C = emit(IR, &Image);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    if (Mode == 0) {
      EXPECT_EQ(C.find("guard"), std::string::npos) << C;
      checkAddresses(IR, Image, {"skip", "visit"}, 6, "& 4", 1);
    }
    auto H = harness(R"(
      if (n >= 40) expect(1, n);
      uint32_t bit = seed & (n < 40 ? 4u : MASK);
      if (bit) expect(2, seed);
      if (seed & 8) expect(3, n);
      expected = seed;
      if (COPIES)
        expected = (seed & 8) ? n : bit ? 7 : seed;
      expect(4, expected);
    )");
    replaceAll(H, "MASK", std::to_string(Mask));
    replaceAll(H, "COPIES", Copies ? "1" : "0");
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, AFailedFirstTestSkipsTheSecondAndItsWork) {
  const std::string Template = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  switch i32 %n, label %first [i32 0, label %done
                               i32 7, label %done]
first:
  %a = icmp ult i32 %seed, 9
  br i1 %a, label %second, label %join
second:
  PREFIX
  %b = icmp ult i32 %n, BOUND
  br i1 %b, label %action, label %join
action:
  call void @observe(i32 2, i32 %n)
  br label %join
join:
  call void @observe(i32 3, i32 %seed)
  br label %done
done:
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  for (bool Named : {false, true})
    for (bool Prefix : {false, true}) {
      SCOPED_TRACE(Named);
      SCOPED_TRACE(Prefix);
      std::string IR = Template;
      replaceAll(IR, "BOUND", Named ? "%seed" : "5");
      replaceAll(IR, "PREFIX",
                 Prefix ? "call void @observe(i32 1, i32 %n)" : "");
      const auto C = emit(IR, &Image);
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      EXPECT_EQ(C.find(" && ") == std::string::npos, Prefix) << C;
      if (!Prefix)
        checkAddresses(IR, Image, {"first", "second"}, 4, " && ", 1);
      auto H = harness(R"(
      if (n != 0 && n != 7) {
        if (PREFIX && seed < 9) expect(1, n);
        if (seed < 9 && n < BOUND) expect(2, n);
        expect(3, seed);
      }
      expected = seed;
    )");
      replaceAll(H, "PREFIX", Prefix ? "1" : "0");
      replaceAll(H, "BOUND", Named ? "seed" : "5");
      runOracle(IR, C, H);
    }
}

TEST(LLVMCImageRegions, AGuardedDecisionCanInitializeItsOwnFlag) {
  // The first branch can enter the action directly. If the second
  // decision has its own work, the guard must stay around that work.
  const std::string Template = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  switch i32 %n, label %first [i32 0, label %done
                               i32 7, label %done]
first:
  %a = icmp ult i32 %seed, 9
  br i1 %a, label %second, label %action
second:
  PREFIX
  %b = icmp ult i32 %n, 5
  br i1 %b, ARMS
action:
  call void @observe(i32 2, i32 %n)
  br label %join
join:
  call void @observe(i32 3, i32 %seed)
  br label %done
done:
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  for (bool Take : {false, true})
    for (bool Prefix : {false, true}) {
      SCOPED_TRACE(Take);
      SCOPED_TRACE(Prefix);
      auto IR = Template;
      replaceAll(IR, "PREFIX",
                 Prefix ? "call void @observe(i32 1, i32 %n)" : "");
      replaceAll(IR, "ARMS",
                 Take ? "label %action, label %join"
                      : "label %join, label %action");
      const auto C = emit(IR, &Image);
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      const auto Op = Take ? " || " : " && ";
      EXPECT_EQ(C.find(Op) == std::string::npos, Prefix) << C;
      if (!Prefix) {
        // The paired tests have no other consumer. Keep their address
        // records on the if, not on a single-use temporary above it.
        ASSERT_NE(C.find(Op), std::string::npos) << C;
        auto Line = C.rfind('\n', C.find(Op));
        EXPECT_LT(C.find("if (", Line), C.find(Op)) << C;
        checkAddresses(IR, Image, {"first", "second"}, 4, Op, 1);
      }
      auto H = harness(R"(
      if (n != 0 && n != 7) {
        if (seed < 9 && PREFIX) expect(1, n);
        if (seed >= 9 || ((n < 5) == TAKE)) expect(2, n);
        expect(3, seed);
      }
      expected = seed;
    )");
      replaceAll(H, "PREFIX", Prefix ? "1" : "0");
      replaceAll(H, "TAKE", Take ? "1" : "0");
      runOracle(IR, C, H);
    }
}

TEST(LLVMCImageRegions, ATestAgainstNullCanShareAHeader) {
  const std::string Template = R"(
declare void @observe(i32, i32)
define i32 @exercise(ptr %p, i32 %n) {
entry:
  switch i32 %n, label %first [i32 0, label %done
                               i32 7, label %done]
first:
  %valid = icmp ne ptr %p, null
  br i1 %valid, label %second, label %join
second:
  PREFIX
  %small = icmp ult i32 %n, 6
  br i1 %small, label %action, label %join
action:
  call void @observe(i32 2, i32 %n)
  br label %join
join:
  call void @observe(i32 3, i32 %n)
  br label %done
done:
  ret i32 %n
})";
  neverd::BinaryImage Image;
  for (bool Prefix : {false, true}) {
    SCOPED_TRACE(Prefix);
    auto IR = Template;
    replaceAll(IR, "PREFIX", Prefix ? "call void @observe(i32 1, i32 %n)" : "");
    auto C = emit(IR, &Image);
    EXPECT_EQ(C.find(" && ") == std::string::npos, Prefix) << C;
    if (!Prefix)
      checkAddresses(IR, Image, {"first", "second"}, 4, " && ", 1);
    auto H = harness(R"(
      expected=n;
      if (n != 0 && n != 7) {
        if (PREFIX && seed) expect(1, n);
        if (seed && n < 6) expect(2, n);
        expect(3, n);
      }
    )");
    replaceAll(H, "PREFIX", Prefix ? "1" : "0");
    replaceAll(H, "exercise(uint32_t,uint32_t)", "exercise(void*,uint32_t)");
    replaceAll(H, "exercise(seed,n)", "exercise(seed ? &seed : 0,n)");
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, ElseIfKeepsTheInnerPredicateAndItsOwnSideEffects) {
  const std::string Template = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  switch i32 %seed, label %first [i32 0, label %done
                                  i32 7, label %done]
first:
  %a = icmp ult i32 %n, 2
  br i1 %a, label %one, label %second
one:
  call void @observe(i32 1, i32 %n)
  br label %join
second:
  PREFIX
  %b = icmp ult i32 %n, 5
  br i1 %b, label %two, label %three
two:
  call void @observe(i32 2, i32 %n)
  br label %join
three:
  call void @observe(i32 3, i32 %n)
  br label %join
join:
  call void @observe(i32 4, i32 %seed)
  br label %done
done:
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  for (bool Reversed : {false, true}) {
    SCOPED_TRACE(Reversed);
    for (bool Prefix : {false, true}) {
      SCOPED_TRACE(Prefix);
      std::string IR = Template;
      if (Reversed) {
        replaceAll(IR, "icmp ult i32 %n, 2", "icmp uge i32 %n, 2");
        replaceAll(IR, "label %one, label %second",
                   "label %second, label %one");
      }
      replaceAll(IR, "PREFIX",
                 Prefix ? "call void @observe(i32 5, i32 %n)" : "");
      const auto C = emit(IR, &Image);
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      EXPECT_EQ(C.find("} else if (") == std::string::npos, Prefix) << C;
      auto H = harness(R"(
      if (seed != 0 && seed != 7) {
        if (PREFIX && n >= 2) expect(5, n);
        expect(n < 2 ? 1 : n < 5 ? 2 : 3, n);
        expect(4, seed);
      }
      expected = seed;
    )");
      replaceAll(H, "PREFIX", Prefix ? "1" : "0");
      runOracle(IR, C, H);
    }
  }
}

TEST(LLVMCImageRegions, AnEmptySplitDoesNotReserveAnArm) {
  const std::string Template = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %frame = alloca [64 x i8], align 8
  %slot = getelementptr i8, ptr %frame, i64 16
  switch i32 %seed, label %check [i32 0, label %done
                                  i32 7, label %done]
check:
  %a = icmp ult i32 %n, 3
  br i1 %a, label %split, label %other
split:
  %next = add i32 %seed, 3
  br label %join
other:
  call void @observe(i32 1, i32 %seed)
  br label %join
join:
  %v = phi i32 [%next, %split], [%n, %other]
  store i32 %v, ptr %slot, align 4
  ACTION
  br label %done
done:
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  for (bool Used : {false, true}) {
    SCOPED_TRACE(Used);
    std::string IR = Template;
    replaceAll(IR, "ACTION", Used ? "call void @observe(i32 2, i32 %v)" : "");
    const auto C = emit(IR, &Image);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    if (!Used)
      EXPECT_EQ(C.find("else {"), std::string::npos) << C;
    auto H = harness(R"(
      if (seed != 0 && seed != 7) {
        if (n >= 3) expect(1, seed);
        if (USED) expect(2, n < 3 ? seed + 3 : n);
      }
      expected = seed;
    )");
    replaceAll(H, "USED", Used ? "1" : "0");
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, AnUnusedSplitSeedIsNotAScalarElse) {
  std::string IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %a = icmp ult i32 %n, 4
  br i1 %a, label %work, label %split
work:
  call void @observe(i32 1, i32 %seed)
  br label %join
split:
  %unused = call i32 @missing()
  br label %join
join:
  br label %loop
loop:
  %i = phi i32 [0, %join], [%step, %loop]
  call void @observe(i32 2, i32 %i)
  %step = add i32 %i, 1
  %repeat = icmp ult i32 %step, 2
  br i1 %repeat, label %loop, label %end
end:
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("else {"), std::string::npos) << C;
  replaceAll(IR, "%unused = call i32 @missing()",
             "call void @observe(i32 3, i32 %n)");
  runOracle(IR, emit(IR, &Image), harness(R"(
    if (n < 4) expect(1, seed);
    else expect(3, n);
    expect(2, 0);
    expect(2, 1);
    expected = seed;
  )"));
}

std::string guardedReadProgram(llvm::StringRef Width, llvm::StringRef Read,
                               llvm::StringRef Join = {}) {
  std::string Program = R"(
declare void @observe(i32, i32)
declare i32 @live(i32)
declare WIDTH @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %skip = icmp ult i32 %n, 7
  br i1 %skip, label %join, label %start
start:
  %v = call i32 @live(i32 %n)
READ
  %take = icmp ugt i32 %n, 9
  br i1 %take, label %b0, label %join
)";
  for (unsigned I = 0; I < 6; ++I) {
    auto N = std::to_string(I);
    Program += "b" + N + ":\n  %t" + N + " = icmp ugt i32 %n, " +
               std::to_string(I + 12) + "\n  br i1 %t" + N + ", label %b" +
               std::to_string(I + 1) + ", label %s" + N + "\n";
  }
  Program += "b6:\n  call void @observe(i32 1, i32 %v)\n  br label %s5\n";
  for (unsigned Count = 6; Count > 0; --Count) {
    const unsigned I = Count - 1;
    Program += "s" + std::to_string(I) + ":\n  call void @observe(i32 " +
               std::to_string(I + 2) + ", i32 %n)\n  br label %" +
               (I ? "s" + std::to_string(I - 1) : "join") + "\n";
  }
  Program += R"(join:
JOIN
  call void @observe(i32 14, i32 %seed)
  ret i32 %seed
})";
  replaceAll(Program, "WIDTH", Width);
  replaceAll(Program, "READ", Read);
  replaceAll(Program, "JOIN", Join);
  return Program;
}

TEST(LLVMCImageRegions, AFailedObservationKeepsItsDependentReadsInside) {
  // A deep arm is normally worth separating. Once a required input is
  // missing, a separate sibling would appear to read v on the bypass:
  // the assignment and the test leading to that arm cannot both finish.
  const auto Program =
      guardedReadProgram("i32", R"(  %lost = call i32 @missing()
  call void @observe(i32 0, i32 %lost))");
  neverd::BinaryImage Image;
  enum class Input { Live, Missing, Masked };
  for (auto Kind : {Input::Live, Input::Missing, Input::Masked}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    const bool Missing = Kind != Input::Live;
    auto IR = Program;
    if (!Missing)
      replaceAll(IR, "call i32 @missing()", "add i32 %n, 1");
    // Transport to a mask defers the failed read to the call.
    if (Kind == Input::Masked)
      replaceAll(IR, "%lost = call i32 @missing()",
                 R"(%word = call i32 @missing()
  %lost = and i32 %word, -16)");
    auto C = emit(IR, &Image);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_EQ(C.find("__builtin_trap()") != std::string::npos, Missing) << C;
    auto H = harness(R"(
      if (MISSING && n >= 7) continue;
      if (n >= 7) {
        expect(0, n+1);
        if (n > 9) {
          if (n > 17) expect(1, n+1);
          for (int i = 5; i >= 0; --i)
            if (!i || n > 11 + i) expect(i+2, n);
        }
      }
      expect(14, seed);
      expected = seed;
    )");
    // The failing path is checked by Clang, not executed by the oracle.
    replaceAll(H, "MISSING", Missing ? "1" : "0");
    H += R"(
uint32_t live(uint32_t x) { return x + 1; }
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, ForwardingAMissingValueIsNotAnObservation) {
  // Only the PHI input from start is unknown. Dropping its truncation
  // should give the same branches as passing that input directly.
  llvm::StringRef Join =
      R"(  %saved = phi i32 [ 1, %entry ], [ %low, %start ], [ %v, %s0 ]
  call void @observe(i32 0, i32 %saved))";
  auto Direct = guardedReadProgram("i32", "  %low = call i32 @missing()", Join);
  auto ViaCast = guardedReadProgram("i64", R"(  %lost = call i64 @missing()
  %low = trunc i64 %lost to i32)",
                                    Join);
  neverd::BinaryImage Image;
  auto C = emit(ViaCast, &Image);
  EXPECT_EQ(C, emit(Direct, &Image));
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_NE(C.find("__builtin_trap()"), std::string::npos) << C;

  // Check both known inputs, including the path through start. The dummy
  // value returned to native IR must not be observed on either path.
  auto H = harness(R"(
      if (n >= 7 && n <= 9) continue;
      if (n > 9) {
        if (n > 17) expect(1, n+1);
        for (int i = 5; i >= 0; --i)
          if (!i || n > 11 + i) expect(i+2, n);
      }
      expect(0, n < 7 ? 1 : n+1);
      expect(14, seed);
      expected = seed;
  )");
  H += R"(
uint32_t live(uint32_t x) { return x + 1; }
uint64_t missing(void) { return UINT64_MAX; }
)";
  runOracle(ViaCast, C, H);
}

TEST(LLVMCImageRegions, AnUnusedStateMarkerIsNotAConditionalAction) {
  std::string IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  switch i32 %n, label %join [i32 0, label %path
                              i32 1, label %test]
test:
  switch i32 %seed, label %join [i32 0, label %path]
path:
  %unused = call i32 @missing()
  br label %join
join:
  call void @observe(i32 2, i32 %n)
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(C.find("guard"), std::string::npos) << C;
  // A real call in the same position still belongs to those two paths.
  replaceAll(IR, "%unused = call i32 @missing()",
             "call void @observe(i32 1, i32 %seed)");
  C = emit(IR, &Image);
  runOracle(IR, C, harness(R"(
      if (n == 0 || (n == 1 && seed == 0))
        expect(1, seed);
      expect(2, n);
      expected = seed;
    )"));
}

TEST(LLVMCImageRegions, RetryAndBypassKeepTheObservedValue) {
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %slot = alloca i32, align 4
  %value = and i32 %n, 3
  store volatile i32 %value, ptr %slot, align 4
  %guess = and i32 %seed, 3
  %skip = icmp eq i32 %guess, 0
  br i1 %skip, label %done, label %first
first:
  %initial = cmpxchg ptr %slot, i32 %guess, i32 0 acq_rel acquire
  %won = extractvalue {i32, i1} %initial, 1
  br i1 %won, label %use, label %retry
retry:
  %observed = load volatile i32, ptr %slot, align 4
  call void @observe(i32 1, i32 %observed)
  %again = cmpxchg ptr %slot, i32 %observed, i32 0 acq_rel acquire
  %ok = extractvalue {i32, i1} %again, 1
  br i1 %ok, label %test, label %retry
test:
  %empty = icmp eq i32 %observed, 0
  br i1 %empty, label %done, label %use
use:
  %old = phi i32 [%guess, %first], [%observed, %test]
  call void @observe(i32 2, i32 %old)
  br label %done
done:
  %result = phi i32 [17, %entry], [23, %test], [%old, %use]
  %remaining = load volatile i32, ptr %slot, align 4
  call void @observe(i32 3, i32 %remaining)
  ret i32 %result
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_NE(C.find("do {"), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("__atomic_compare_exchange_n("), 2u);
  EXPECT_EQ(C.find(".field_"), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("&(uint32_t){"), 2u) << C;
  runOracle(IR, C, harness(R"(
      uint32_t guess = seed & 3, value = n & 3;
      if (guess && value != guess) expect(1, value);
      if (guess && value) expect(2, value);
      expect(3, guess ? 0 : value);
      expected = !guess ? 17 : value ? value : 23;
)"));
}

TEST(LLVMCImageRegions, ObservedOldWordsStillComeFromTheOnlyAttempt) {
  // Reading the old word asks for both fields. Even on failure it must be
  // the value at the attempt, not a new load or the initial guess.
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %slot = alloca i32, align 4
  store volatile i32 %n, ptr %slot, align 4
  %pair = cmpxchg volatile ptr %slot, i32 %seed, i32 42 acq_rel acquire
  %won = extractvalue {i32, i1} %pair, 1
  %old = extractvalue {i32, i1} %pair, 0
  br i1 %won, label %yes, label %done
yes:
  call void @observe(i32 1, i32 %seed)
  br label %done
done:
  %remaining = load volatile i32, ptr %slot, align 4
  call void @observe(i32 2, i32 %remaining)
  ret i32 %old
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(llvm::StringRef(C).count("__atomic_compare_exchange_n("), 1u);
  EXPECT_EQ(C.find("&(uint32_t){"), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      if (seed == n) expect(1, seed);
      expect(2, seed == n ? 42 : n);
      expected = n;
)"));
}

TEST(LLVMCImageRegions, OnlyAProvenNonzeroIncomingCanShareTheTailTest) {
  // A merge can use its own incoming value as a guard only if the other
  // path proves it nonzero. The unguarded first path must still observe zero.
  for (bool Transfers : {false, true})
    for (bool Proved : {false, true}) {
      SCOPED_TRACE(Transfers);
      SCOPED_TRACE(Proved);
      std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %value = and i32 %seed, 3
  %alternate = and i32 %n, 3
  %skip = icmp eq i32 %value, 0
  br i1 %skip, label %finish, label %first
first:
  %won = icmp ult i32 %n, 100
  br i1 %won, label %work, label %check
check:
  call void @observe(i32 1, i32 %alternate)
  %empty = icmp eq i32 %alternate, 0
  br i1 %empty, label %finish, label %work
work:
  %chosen = phi i32 [%value, %first], [%alternate, %check]
  call void @observe(i32 2, i32 %chosen)
  br label %finish
finish:
  call void @observe(i32 3, i32 %seed)
  ret i32 %seed
})";
      // The continuation can have different parallel copies on every
      // incoming edge, including the path that never calls observe(2).
      if (Transfers) {
        replaceAll(
            IR,
            "finish:\n  call void @observe(i32 3, i32 %seed)\n  ret i32 %seed",
            R"(
finish:
  %a = phi i32 [%seed, %entry], [%alternate, %check], [%n, %work]
  %b = phi i32 [%n, %entry], [%seed, %check], [%value, %work]
  call void @observe(i32 3, i32 %a)
  ret i32 %b)");
      }
      if (!Proved)
        replaceAll(IR, "icmp eq i32 %value, 0", "icmp eq i32 %n, 0");
      neverd::BinaryImage Image;
      const auto C = emit(IR, &Image);
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      if (Proved)
        EXPECT_EQ(C.find("bool guard"), std::string::npos) << C;
      auto Oracle = harness(R"(
      uint32_t value=seed&3, alt=n&3;
      if (ENTER) {
        if (n<100) expect(2,value);
        else { expect(1,alt); if (alt) expect(2,alt); }
      }
      if (!TRANSFERS) { expect(3,seed); expected=seed; }
      else if (!ENTER) { expect(3,seed); expected=n; }
      else if (n>=100 && !alt) { expect(3,alt); expected=seed; }
      else { expect(3,n); expected=value; }
)");
      replaceAll(Oracle, "TRANSFERS", Transfers ? "1" : "0");
      replaceAll(Oracle, "ENTER", Proved ? "value" : "n");
      runOracle(IR, C, Oracle);
    }
}

TEST(LLVMCImageRegions, InlinedGuardedJoinKeepsBothOutgoingTransfers) {
  // The decrement folds into its outgoing PHI copy. The guard still owns
  // both transfers, including the zero bypass from check.
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %have = icmp ne i32 %seed, 0
  br i1 %have, label %first, label %check
first:
  %take = icmp ult i32 %n, 100
  br i1 %take, label %work, label %finish
check:
  %ready = icmp ne i32 %n, 0
  br i1 %ready, label %work, label %finish
work:
  %chosen = phi i32 [%seed, %first], [%n, %check]
  %dec = sub i32 %chosen, 1
  br label %finish
finish:
  %left = phi i32 [0, %first], [0, %check], [%dec, %work]
  %used = phi i32 [%seed, %first], [0, %check], [1, %work]
  call void @observe(i32 1, i32 %left)
  ret i32 %used
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  runOracle(IR, C, harness(R"(
      uint32_t chosen=seed?seed:n;
      if (chosen && (!seed || n<100)) { expect(1,chosen-1); expected=1; }
      else { expect(1,0); expected=seed; }
)"));
}

TEST(LLVMCImageRegions, RetryCanEnterAtTheLoadOrTheFirstAttempt) {
  // The first compare reuses the incoming value on one path. A refresh or
  // any failed attempt must instead enter at the volatile read. Force 0..3
  // failures without relying on thread scheduling.
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %slot = alloca i32, align 4
  store volatile i32 %seed, ptr %slot, align 4
  %bound = and i32 %n, 3
  %mask = and i32 %n, 4
  %refresh = icmp ne i32 %mask, 0
  br i1 %refresh, label %touch, label %attempt
touch:
  call void @observe(i32 1, i32 %seed)
  br label %reload
reload:
  %count = phi i32 [0, %touch], [%next, %attempt]
  %read = load volatile i32, ptr %slot, align 4
  call void @observe(i32 2, i32 %read)
  br label %attempt
attempt:
  %i = phi i32 [0, %entry], [%count, %reload]
  %old = phi i32 [%seed, %entry], [%read, %reload]
  %next = add i32 %i, 1
  %flip = xor i32 %old, 1
  %busy = icmp ult i32 %i, %bound
  %actual = select i1 %busy, i32 %flip, i32 %old
  store volatile i32 %actual, ptr %slot, align 4
  %pair = cmpxchg ptr %slot, i32 %old, i32 0 acq_rel acquire
  %won = extractvalue {i32, i1} %pair, 1
  br i1 %won, label %done, label %reload
done:
  call void @observe(i32 3, i32 %old)
  ret i32 %old
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("__atomic_compare_exchange_n("), 1u);
  runOracle(IR, C, harness(R"(
      uint32_t old=seed;
      if (n&4) { expect(1, seed); expect(2, old); }
      for (unsigned i=0; i<(n&3); ++i) { old^=1; expect(2,old); }
      expect(3, old);
      expected=old;
)"));
}

TEST(LLVMCImageRegions, AlternateEntryDoesNotRepeatTheInitialDecision) {
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %first = trunc i32 %seed to i1
  %count = add i32 %n, 1
  br i1 %first, label %left, label %right
left:
  %x = phi i32 [%seed, %entry], [%b, %right]
  %i = phi i32 [%count, %entry], [%j1, %right]
  call void @observe(i32 1, i32 %x)
  %a = add i32 %x, 5
  %i1 = sub i32 %i, 1
  %go = icmp ne i32 %i1, 0
  br i1 %go, label %right, label %done
right:
  %y = phi i32 [%seed, %entry], [%a, %left]
  %j = phi i32 [%count, %entry], [%i1, %left]
  call void @observe(i32 2, i32 %y)
  %b = xor i32 %y, 135
  %j1 = sub i32 %j, 1
  %again = icmp ne i32 %j1, 0
  br i1 %again, label %left, label %done
done:
  %result = phi i32 [%a, %left], [%b, %right]
  call void @observe(i32 3, i32 %result)
  ret i32 %result
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      uint32_t value=seed;
      for (unsigned i=0; i<=n; ++i) {
        if ((i^seed)&1) { expect(1,value); value+=5; }
        else { expect(2,value); value^=135; }
      }
      expect(3,value);
      expected=value;
)"));
}

TEST(LLVMCImageRegions, CrossedJoinsKeepAllFourIncomingValues) {
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %first = trunc i32 %seed to i1
  br i1 %first, label %left, label %right
left:
  call void @observe(i32 1, i32 %seed)
  %small = icmp ult i32 %n, 37
  br i1 %small, label %a, label %b
right:
  call void @observe(i32 2, i32 %n)
  %large = icmp ugt i32 %n, 190
  br i1 %large, label %b, label %a
a:
  %x = phi i32 [12, %left], [21, %right]
  call void @observe(i32 3, i32 %x)
  br label %done
b:
  %y = phi i32 [%n, %left], [%seed, %right]
  call void @observe(i32 4, i32 %y)
  br label %done
done:
  %result = phi i32 [%x, %a], [%y, %b]
  call void @observe(i32 5, i32 %result)
  ret i32 %result
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      if (seed&1) {
        expect(1,seed);
        if (n<37) { expected=12; expect(3,12); }
        else { expected=n; expect(4,n); }
      } else {
        expect(2,n);
        if (n>190) { expected=seed; expect(4,seed); }
        else { expected=21; expect(3,21); }
      }
      expect(5,expected);
)"));
}

class ExerciseSymbols final : public neverd::NullDebugContext {
public:
  bool Typed = false;
  std::optional<neverd::FunctionSym>
  resolveFunction(neverd::va_t Address) const override {
    if (Address != 0x1000)
      return std::nullopt;
    neverd::FunctionSym F;
    F.Name = "exercise";
    F.Addr = Address;
    F.PlatformConvention = Typed;
    if (Typed) {
      F.ReturnType = neverd::NdType::makeInt(4, false);
      F.Params = {{"seed", F.ReturnType}, {"n", F.ReturnType}};
    }
    return F;
  }
};

TEST(LLVMCImageRegions, ReturnAfterAnUnusedSeedNeedsNoLabel) {
  // The scan expects to inline both early returns. Only the second
  // still has a state marker in front of it.
  std::string IR = R"(
declare i32 @missing() "neverd.source.unknown-value"
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %zero = icmp eq i32 %n, 0
  br i1 %zero, label %first, label %test
test:
  %one = icmp eq i32 %n, 1
  br i1 %one, label %second, label %work
work:
  %take = icmp eq i32 %seed, 0
  br i1 %take, label %record, label %skip
skip:
  ret i32 %seed
record:
  call void @observe(i32 1, i32 %n)
  ret i32 %n
first:
  ret i32 %seed
second:
  %unused = call i32 @missing()
  ret i32 %seed
})";
  neverd::BinaryImage Image;
  auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  auto H = harness(R"(
      if (n >= 2 && seed == 0) expect(1, n);
      expected = n >= 2 && seed == 0 ? n : seed;
  )");
  H += "uint32_t missing(void) { return UINT32_MAX; }\n";
  runOracle(IR, C, H);
}

TEST(LLVMCImageRegions, AnEmptyEdgeStillTransfersMissingState) {
  const std::string IR = R"(
declare i32 @missing() "neverd.source.unknown-value"
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %a = icmp ult i32 %n, 4
  br i1 %a, label %work, label %split
work:
  call void @observe(i32 1, i32 %seed)
  br label %join
split:
  %blank = call i32 @missing()
  br label %join
join:
  %v = phi i32 [ %blank, %split ], [ %seed, %work ]
  %r = add i32 %v, 1
  ret i32 %r
})";
  neverd::BinaryImage Image;
  auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_NE(C.find("__builtin_trap()"), std::string::npos) << C;
  // The other path has a real value and must never see this diagnostic.
  auto H = harness(R"(
      if (n >= 4) continue;
      expect(1, seed);
      expected = seed + 1;
  )");
  H += "uint32_t missing(void) { return UINT32_MAX; }\n";
  runOracle(IR, C, H);
}

TEST(LLVMCImageRegions, LongBodiesCanStillUseDirectLoopEdges) {
  // Use a marker that survives IR simplification but needs no statement
  // in C. The loop exits and the zero-trip path must not pick up copies
  // from retry edges when the function exceeds the scalar scan budget.
  std::string IR = R"(
declare void @observe(i32, i32)
declare void @llvm.sideeffect()
define i32 @exercise(i32 %seed, i32 %n) {
entry:
)";
  for (int I = 0;
       I < neverd::limits::backend::kLLVMCScalarRegionsBuildInstructionsLimit;
       ++I)
    IR += "  call void @llvm.sideeffect()\n";
  IR += R"(
  %zero = icmp eq i32 %n, 0
  br i1 %zero, label %end, label %first
first:
  %i = phi i32 [0, %entry], [%next, %first]
  %sum = phi i32 [%seed, %entry], [%add, %first]
  %add = add i32 %sum, %i
  call void @observe(i32 1, i32 %add)
  %next = add i32 %i, 1
  %again = icmp ult i32 %next, %n
  br i1 %again, label %first, label %second
second:
  %j = phi i32 [%n, %first], [%prev, %second]
  %old = phi i32 [%add, %first], [%sub, %second]
  %sub = sub i32 %old, %j
  call void @observe(i32 2, i32 %sub)
  %prev = sub i32 %j, 1
  %last = icmp eq i32 %prev, 0
  br i1 %last, label %end, label %second
end:
  %result = phi i32 [%seed, %entry], [%sub, %second]
  ret i32 %result
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(llvm::StringRef(C).count("goto "), 0u);
  runOracle(IR, C, harness(R"(
    uint32_t s = seed;
    for (uint32_t i=0; i<n; ++i) { s += i; expect(1, s); }
    for (uint32_t j=n; j; --j) { s -= j; expect(2, s); }
    expected = s;
  )"));
}

TEST(LLVMCImageRegions, LargeBodiesCanEndAtAnIsolatedReturnPhi) {
  // Either of the first two tests can pick short. The observation
  // between them must not move out of the first branch. An actual
  // call in the end block, unlike a bare return, must stay shared.
  // The unused xor disappears after early return distribution, leaving
  // a single PHI and return for the control-only projection.
  std::string Prefix = R"(
declare void @observe(i32, i32)
declare void @llvm.sideeffect()
define i32 @exercise(i32 %seed, i32 %n) {
entry:
)";
  for (int I = 0;
       I < neverd::limits::backend::kLLVMCScalarRegionsBuildInstructionsLimit;
       ++I)
    Prefix += "  call void @llvm.sideeffect()\n";
  Prefix += R"(
  %go = icmp ugt i32 %n, 4
  br i1 %go, label %check, label %short
check:
  call void @observe(i32 1, i32 %n)
  %again = icmp ne i32 %n, 6
  br i1 %again, label %long, label %short
long:
  call void @observe(i32 2, i32 %seed)
  br label %end
short:
  call void @observe(i32 3, i32 %n)
  br label %end
end:
  %result = phi i32 [ %seed, %long ], [ 7, %short ]
  %unused = xor i32 %n, 7
)";
  for (bool Shared : {false, true}) {
    SCOPED_TRACE(Shared);
    std::string IR = Prefix;
    if (Shared)
      IR += "  call void @observe(i32 4, i32 %result)\n";
    IR += "  ret i32 %result\n}";
    neverd::BinaryImage Image;
    const auto C = emit(IR, &Image);
    if (!Shared) {
      EXPECT_EQ(llvm::StringRef(C).count("goto "), 0u) << C;
      EXPECT_EQ(llvm::StringRef(C).count("guard"), 0u) << C;
    } else {
      EXPECT_EQ(llvm::StringRef(C).count("observe(4,"), 1u) << C;
    }
    std::string Effects = R"(
      if (n > 4) expect(1, n);
      if (n > 4 && n != 6) {
        expect(2, seed);
        expected = seed;
      } else {
        expect(3, n);
        expected = 7;
      }
    )";
    if (Shared)
      Effects += "    expect(4, expected);\n";
    runOracle(IR, C, harness(Effects));
  }
}

TEST(LLVMCImageRegions, NamedTrappingEntryPreservesTheJoinTransfers) {
  // Two disjoint cold reads share different joins with the live path.
  // Their original order separates both transfers from their targets.
  auto IR = guardedReadProgram("i32", "", R"(  %value = phi i32
    [ %n, %entry ], [ %second, %stop2 ], [ %r, %resume ], [ %v, %s0 ])");
  replaceAll(IR, "label %join, label %start", R"(label %join, label %check
check:
  %bad = icmp eq i32 %n, 7
  br i1 %bad, label %stop, label %next
next:
  %other = icmp eq i32 %n, 8
  br i1 %other, label %stop2, label %start
stop:
  %lost = call i32 @missing()
  call void @observe(i32 0, i32 %lost)
  br label %resume
stop2:
  %second = call i32 @missing()
  call void @observe(i32 0, i32 %second)
  br label %join)");
  replaceAll(IR, "label %b0, label %join", R"(label %b0, label %resume
resume:
  %r = phi i32 [ %lost, %stop ], [ %seed, %start ]
  call void @observe(i32 13, i32 %r)
  br label %join)");
  replaceAll(IR, "ret i32 %seed", "ret i32 %value");
  neverd::BinaryImage Image;
  ExerciseSymbols Debug;
  for (bool Typed : {false, true}) {
    SCOPED_TRACE(Typed);
    Debug.Typed = Typed;
    auto C = emit(IR, &Image, &Debug);
    // Both the hot path and one cold join can fall through.
    EXPECT_LE(llvm::StringRef(C).count("goto "), 5u) << C;
    EXPECT_NE(C.find("__builtin_trap()"), std::string::npos) << C;
    // Check the failed observation in C, but never run its trapping path.
    auto H = harness(R"(
      if (n == 7 || n == 8) continue;
      if (n == 9) expect(13, seed);
      if (n > 9) {
        if (n > 17) expect(1, n+1);
        for (int i = 5; i >= 0; --i)
          if (!i || n > 11 + i) expect(i+2, n);
      }
      expect(14, seed);
      expected = n < 7 ? n : n > 9 ? n+1 : seed;
    )");
    H += R"(
uint32_t live(uint32_t x) { return x + 1; }
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, CountOnlyTheTransfersLeftBetweenChains) {
  // Two cold inputs are distinct section entries. Their join also
  // accepts values from the live path. Do not charge the section
  // planner for an edge it eliminates through fallthrough.
  const char *IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %first = icmp eq i32 %n, 7
  br i1 %first, label %one, label %next
one:
  %x = call i32 @missing()
  call void @observe(i32 2, i32 %x)
  br label %join
next:
  %second = icmp eq i32 %n, 8
  br i1 %second, label %two, label %check
check:
  %large = icmp ugt i32 %n, 9
  br i1 %large, label %work, label %join
work:
  call void @observe(i32 1, i32 %n)
  %large2 = icmp ugt i32 %n, 13
  br i1 %large2, label %again, label %live
again:
  call void @observe(i32 5, i32 %seed)
  br label %live
live:
  %changed = add i32 %seed, %n
  br label %join
two:
  %y = call i32 @missing()
  call void @observe(i32 3, i32 %y)
  br label %join
join:
  %v = phi i32 [ %seed, %check ], [ %changed, %live ], [ %x, %one ], [ %y, %two ]
  call void @observe(i32 4, i32 %v)
  ret i32 %v
})";
  neverd::BinaryImage Image;
  ExerciseSymbols Debug;
  for (bool Typed : {false, true}) {
    SCOPED_TRACE(Typed);
    Debug.Typed = Typed;
    auto C = emit(IR, &Image, &Debug);
    // Counting the fallthrough charges five transfers, enough to reject
    // the region and print eight gotos. Only four remain after layout.
    EXPECT_LE(llvm::StringRef(C).count("goto "), 4u) << C;
    EXPECT_GE(llvm::StringRef(C).count("__builtin_trap()"), 2u) << C;
    auto H = harness(R"(
      if (n == 7 || n == 8) continue;
      if (n > 9) expect(1, n);
      if (n > 13) expect(5, seed);
      expected = n > 9 ? seed + n : seed;
      expect(4, expected);
    )");
    H += R"(
uint32_t missing(void) { __builtin_trap(); }
)";
    EXPECT_EQ(llvm::StringRef(C).count("observe(4, "), 1u) << C;
    runOracle(IR, C, H);

    // A dead calculation vanishes after the early return-edge pass.
    // Without the final call there is only the selected value to return.
    std::string Tail = IR;
    replaceAll(Tail, "call void @observe(i32 4, i32 %v)",
               "%unused = xor i32 %v, 1");
    const auto Direct = emit(Tail, &Image, &Debug);
    EXPECT_EQ(Direct.find("goto L_join;"), std::string::npos) << Direct;
    EXPECT_GE(llvm::StringRef(Direct).count("__builtin_trap()"), 2u) << Direct;
    replaceAll(H, "expect(4, expected);", "");
    runOracle(Tail, Direct, H);
  }
}

TEST(LLVMCImageRegions, ASharedReturnLeavesRoomForTheLastGuardedRead) {
  // Each edge can return its own value. The read is reachable only
  // after both checks; it must not be speculated at either check.
  // The optional third observation gives the ordinary writer one
  // more referenced block. Neither layout actually needs a label.
  for (bool Work : {false, true}) {
    SCOPED_TRACE(Work);
    std::string IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %small = icmp ult i32 %n, 2
  br i1 %small, label %done, label %check
check:
  call void @observe(i32 1, i32 %n)
  %large = icmp ugt i32 %n, 7
  br i1 %large, label %done, label %between
between:
  call void @observe(i32 2, i32 %seed)
  %bad = icmp eq i32 %n, 7
  br i1 %bad, label %fail, label %done
fail:
  %x = call i32 @missing()
  call void @observe(i32 3, i32 %x)
  br label %done
done:
  %v = phi i32 [ %n, %entry ], [ %seed, %check ], [ 42, %between ], [ %n, %fail ]
  %unused = xor i32 %v, 1
  ret i32 %v
})";
    if (Work)
      replaceAll(IR, "label %done, label %between",
                 R"(label %done, label %inspect
inspect:
  %part = icmp ugt i32 %n, 3
  br i1 %part, label %action, label %between
action:
  call void @observe(i32 4, i32 %seed)
  br label %between)");
    neverd::BinaryImage Image;
    ExerciseSymbols Debug;
    for (bool Typed : {false, true}) {
      SCOPED_TRACE(Typed);
      Debug.Typed = Typed;
      const auto C = emit(IR, &Image, &Debug);
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      EXPECT_EQ(C.find("L_fail:"), std::string::npos) << C;
      EXPECT_EQ(llvm::StringRef(C).count("__builtin_trap()"), 1u) << C;
      EXPECT_EQ(llvm::StringRef(C).count("observe(2, "), 1u) << C;
      EXPECT_EQ(llvm::StringRef(C).count("observe(4, "), unsigned(Work)) << C;
      auto H = harness(R"(
      if (n == 7) continue;
      expected = n;
      if (n >= 2) {
        expect(1, n);
        expected = seed;
        if (n <= 7) {
          WORK
          expect(2, seed);
          expected = 42;
        }
      }
    )");
      replaceAll(H, "WORK", Work ? "if (n > 3) expect(4, seed);" : "");
      H += R"(
uint32_t missing(void) { __builtin_trap(); }
)";
      runOracle(IR, C, H);
    }
  }
}

TEST(LLVMCImageRegions, ARepeatedReturnIsNotAUsefulFallthrough) {
  // The result phi can return directly on both paths. The first branch
  // needs the space below it for the guarded read, not for that return.
  const char *IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %bad = icmp eq i32 %n, 7
  br i1 %bad, label %fail, label %done
done:
  %answer = phi i32 [ %n, %entry ], [ %seed, %fail ], [ %n, %work ]
  %unused = xor i32 %answer, 1
  ret i32 %answer
fail:
  %x = call i32 @missing()
  call void @observe(i32 1, i32 %x)
  %take = icmp ugt i32 %seed, 10
  br i1 %take, label %work, label %done
work:
  call void @observe(i32 2, i32 %seed)
  br label %done
})";
  neverd::BinaryImage Image;
  ExerciseSymbols Debug;
  for (bool Typed : {false, true}) {
    SCOPED_TRACE(Typed);
    Debug.Typed = Typed;
    const auto C = emit(IR, &Image, &Debug);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_EQ(C.find("L_fail:"), std::string::npos) << C;
    EXPECT_EQ(llvm::StringRef(C).count("__builtin_trap()"), 1u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("observe(2, "), 1u) << C;
    auto H = harness(R"(
      if (n == 7) continue;
      expected = n;
    )");
    H += R"(
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, GuardedArmsCanShareAPrivateTerminal) {
  // A failure is consumed only on its own edge. The ordinary switch
  // path is defined and can also enter the join without either read.
  for (bool Outside : {false, true}) {
    SCOPED_TRACE(Outside);
    std::string IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  switch i32 %seed, label %other [i32 0, label %zero
                                 i32 -1, label %allbits]
zero:
  call void @observe(i32 4, i32 %n)
  br label %choose
allbits:
  call void @observe(i32 5, i32 %n)
  br label %choose
other:
  call void @observe(i32 6, i32 %n)
  br label %choose
choose:
  %cold = icmp eq i32 %n, 7
  br i1 %cold, label %first, label %normal
normal:
  ret i32 %n
first:
  %left = call i32 @missing()
  call void @observe(i32 1, i32 %left)
  %once = icmp eq i32 %seed, 0
  br i1 %once, label %join, label %second
second:
  %right = call i32 @missing()
  call void @observe(i32 2, i32 %right)
  br label %join
join:
  %answer = phi i32 [ %n, %first ], [ %seed, %second ]
  call void @observe(i32 3, i32 %answer)
  ret i32 %answer
})";
    if (Outside) {
      replaceAll(IR, "ret i32 %n", "br label %join");
      replaceAll(IR, "[ %seed, %second ]",
                 "[ %seed, %second ], [ %n, %normal ]");
    }
    neverd::BinaryImage Image;
    ExerciseSymbols Debug;
    for (bool Typed : {false, true}) {
      SCOPED_TRACE(Typed);
      Debug.Typed = Typed;
      const auto C = emit(IR, &Image, &Debug);
      const llvm::StringRef Text(C);
      if (!Outside) {
        EXPECT_FALSE(Text.contains("goto L_join;")) << C;
        EXPECT_FALSE(Text.contains("L_join:")) << C;
        EXPECT_LE(Text.count("goto "), 1u) << C;
      }
      EXPECT_EQ(Text.count("__builtin_trap()"), 2u) << C;
      EXPECT_EQ(Text.count("observe(1, (__builtin_trap()"), 1u) << C;
      EXPECT_EQ(Text.count("observe(2, (__builtin_trap()"), 1u) << C;
      EXPECT_EQ(Text.count("observe(3, "), 1u) << C;
      // A second entrance to the join must not execute either
      // guarded read. Its own PHI value must reach the observation.
      auto H = harness(R"(
        if (n == 7) continue;
        expect(seed == 0 ? 4 : seed == UINT32_MAX ? 5 : 6, n);
        SHARED
        expected = n;
      )");
      replaceAll(H, "SHARED", Outside ? "expect(3,n);" : "");
      H += R"(
uint32_t missing(void) { __builtin_trap(); }
)";
      runOracle(IR, C, H);
    }
  }
}

TEST(LLVMCImageRegions, GuardedChecksCanBreakToTheSameFailurePath) {
  // With a dispatch there are already many addressable labels.
  // A short entry must not be rejected for its smaller label budget.
  for (bool Dispatch : {false, true}) {
    SCOPED_TRACE(Dispatch);
    for (bool Outside : {false, true}) {
      SCOPED_TRACE(Outside);
      std::string IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  call void @observe(i32 1, i32 %n)
  %zero = icmp eq i32 %n, 0
  br i1 %zero, label %fail, label %next
next:
  call void @observe(i32 2, i32 %n)
  %small = icmp ult i32 %n, 5
  br i1 %small, label %fail, label %check
check:
  call void @observe(i32 3, i32 %n)
  %large = icmp ugt i32 %n, 9
  br i1 %large, label %fail, label %low
low:
  call void @observe(i32 4, i32 %n)
  %lowbit = and i32 %n, 1
  %even = icmp eq i32 %lowbit, 0
  br i1 %even, label %fail, label %last
last:
  call void @observe(i32 5, i32 %n)
  %invalid = icmp eq i32 %n, 7
  br i1 %invalid, label %first, label %fail
first:
  %x = call i32 @missing()
  call void @observe(i32 6, i32 %x)
  %left = icmp eq i32 %seed, 0
  br i1 %left, label %fail, label %second
second:
  %y = call i32 @missing()
  call void @observe(i32 7, i32 %y)
  %right = icmp eq i32 %seed, 1
  br i1 %right, label %fail, label %other
fail:
  call void @observe(i32 8, i32 %seed)
  br label %done
other:
  %z = call i32 @missing()
  call void @observe(i32 9, i32 %z)
  br label %done
done:
  %answer = phi i32 [ %n, %fail ], [ %seed, %other ]
  ret i32 %answer
})";
      if (Dispatch)
        replaceAll(IR, "entry:\n", R"(entry:
  switch i32 %seed, label %ordinary [i32 0, label %zero_seed
                                    i32 -1, label %last_seed]
zero_seed:
  call void @observe(i32 10, i32 %n)
  br label %initial
last_seed:
  call void @observe(i32 11, i32 %n)
  br label %initial
ordinary:
  call void @observe(i32 12, i32 %n)
  br label %initial
initial:
)");
      if (Outside)
        replaceAll(IR, "entry:\n",
                   "entry:\n  %alt = icmp eq i32 %n, 13\n  br i1 %alt, label "
                   "%second, label %start\nstart:\n");
      neverd::BinaryImage Image;
      ExerciseSymbols Debug;
      for (bool Typed : {false, true}) {
        SCOPED_TRACE(Typed);
        Debug.Typed = Typed;
        const auto C = emit(IR, &Image, &Debug);
        const llvm::StringRef Text(C);
        if (!Outside) {
          EXPECT_FALSE(Text.contains("goto L_first;")) << C;
          EXPECT_FALSE(Text.contains("goto L_second;")) << C;
          EXPECT_LE(Text.count("goto "), 1u) << C;
        }
        EXPECT_EQ(Text.count("__builtin_trap()"), 3u) << C;
        EXPECT_EQ(Text.count("observe(6, (__builtin_trap()"), 1u) << C;
        EXPECT_EQ(Text.count("observe(7, (__builtin_trap()"), 1u) << C;
        EXPECT_EQ(Text.count("observe(8, "), 1u) << C;
        EXPECT_EQ(Text.count("observe(9, (__builtin_trap()"), 1u) << C;
        auto H = harness(R"(
        if (n == 7 || (OUTSIDE && n == 13)) continue;
        if (DISPATCH) expect(seed == 0 ? 10 : seed == UINT32_MAX ? 11 : 12,n);
        expect(1,n);
        if (n != 0) expect(2,n);
        if (n >= 5) expect(3,n);
        if (n >= 5 && n <= 9) {
          expect(4,n);
          if (n & 1) expect(5,n);
        }
        expect(8,seed);
        expected = n;
      )");
        replaceAll(H, "DISPATCH", Dispatch ? "1" : "0");
        replaceAll(H, "OUTSIDE", Outside ? "1" : "0");
        H += R"(
uint32_t missing(void) { __builtin_trap(); }
)";
        runOracle(IR, C, H);
      }
    }
  }
}

TEST(LLVMCImageRegions, AGuardedRetryExitsWithItsOwnValue) {
  const char *IR = R"(
declare void @observe(i32, i32)
declare i32 @missing() "neverd.source.unknown-value"
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %skip = icmp eq i32 %n, 0
  br i1 %skip, label %done, label %check
check:
  %left = phi i32 [ %n, %entry ], [ %next, %step ]
  call void @observe(i32 1, i32 %left)
  %bad = icmp eq i32 %n, 7
  br i1 %bad, label %fail, label %step
fail:
  %x = call i32 @missing()
  call void @observe(i32 2, i32 %x)
  %stop = icmp eq i32 %seed, 0
  br i1 %stop, label %done, label %step
step:
  %next = sub i32 %left, 1
  %last = icmp eq i32 %next, 0
  br i1 %last, label %done, label %check
done:
  %answer = phi i32 [ %seed, %entry ], [ %x, %fail ], [ %left, %step ]
  ret i32 %answer
})";
  neverd::BinaryImage Image;
  ExerciseSymbols Debug;
  for (bool Typed : {false, true}) {
    SCOPED_TRACE(Typed);
    Debug.Typed = Typed;
    const auto C = emit(IR, &Image, &Debug);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    // The missing value is consumed twice: by the cold observation
    // and by its own incoming edge of the result PHI.
    EXPECT_EQ(llvm::StringRef(C).count("__builtin_trap()"), 2u) << C;
    EXPECT_NE(C.find("observe(2, (__builtin_trap()"), std::string::npos) << C;
    EXPECT_NE(C.find("return (__builtin_trap()"), std::string::npos) << C;
    EXPECT_EQ(llvm::StringRef(C).count("observe(1, "), 1u) << C;
    auto H = harness(R"(
      if (n == 7) continue;
      for (uint32_t i = n; i; --i) expect(1, i);
      expected = n ? 1 : seed;
    )");
    H += R"(
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, BothPathsCanFallThroughAtAGuardedJoin) {
  // Entry can fall through to first instead of start. The guarded
  // read then falls through to start with its own PHI input. The
  // normal arm must still bypass the read, including after work.
  for (bool Work : {false, true}) {
    SCOPED_TRACE(Work);
    auto IR = guardedReadProgram("i32", "");
    replaceAll(IR,
               "label %join, label %start\nstart:", R"(label %first, label %next
first:
  %one = call i32 @missing()
  call void @observe(i32 8, i32 %one)
  br label %start
WORK
start:
  %result = phi i32 [ %n, %first ], [ %seed, %normal ])");
    replaceAll(IR, "label %next", Work ? "label %work" : "label %start");
    replaceAll(IR, "%normal", Work ? "%work" : "%entry");
    replaceAll(IR, "WORK",
               Work ? R"(work:
  call void @observe(i32 10, i32 %n)
  br label %start)"
                    : "");
    replaceAll(IR, "ret i32 %seed", "ret i32 %result");
    neverd::BinaryImage Image;
    ExerciseSymbols Debug;
    const auto C = emit(IR, &Image, &Debug);
    EXPECT_LE(llvm::StringRef(C).count("goto "), 1u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("__builtin_trap()"), 1u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("observe(10, "), Work ? 1u : 0u) << C;
    auto H = harness(R"(
      if (n < 7) continue;
      WORK
      if (n > 9) {
        if (n > 17) expect(1, n+1);
        for (int i = 5; i >= 0; --i)
          if (!i || n > 11 + i) expect(i+2, n);
      }
      expect(14, seed);
      expected = seed;
  )");
    replaceAll(H, "WORK", Work ? "expect(10, n);" : "");
    H += R"(
uint32_t live(uint32_t x) { return x + 1; }
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, APrivateGuardedArmKeepsItsOwnCopyAtASharedExit) {
  // First is private, but second may have another incoming edge.
  // Only the edge from first that skips second can supply n at join.
  auto Check = [](bool Shared, bool Early) {
    SCOPED_TRACE(Early);
    SCOPED_TRACE(Shared);
    auto IR = guardedReadProgram("i32", "", R"(  %result = phi i32
    [ %n, %first ], [ %seed, %second ], [ %seed, %start ], [ %v, %s0 ])");
    replaceAll(IR, "label %join, label %start", R"(label %split, label %start
split:
  %bad = call i32 @missing()
  call void @observe(i32 11, i32 %bad)
  %pick = icmp ult i32 %n, 2
  br i1 %pick, label %first, label %second
first:
  %one = call i32 @missing()
  call void @observe(i32 8, i32 %one)
  %retry = icmp eq i32 %seed, 1
  br i1 %retry, label %second, label %join
second:
  %two = call i32 @missing()
  call void @observe(i32 9, i32 %two)
  br label %join)");
    // A separate exit before the choice must not use either arm's
    // PHI copy or prevent the first arm from staying under its test.
    if (Early)
      replaceAll(IR, "  %pick =", R"(  %early = icmp eq i32 %seed, 7
  br i1 %early, label %start, label %choose
choose:
  %pick =)");
    if (Shared) {
      replaceAll(IR, "label %b0, label %join", "label %b0, label %second");
      replaceAll(IR, "[ %seed, %start ], ", "");
    }
    replaceAll(IR, "ret i32 %seed", "ret i32 %result");
    neverd::BinaryImage Image;
    ExerciseSymbols Debug;
    const auto C = emit(IR, &Image, &Debug);
    const llvm::StringRef Text(C);
    EXPECT_LE(Text.count("goto "), (Shared ? 4u : 3u) + Early) << C;
    if (Early) {
      EXPECT_LT(C.find("seed == 7"), C.find("goto L_start;")) << C;
      EXPECT_LT(C.find("goto L_start;"), C.find("n < 2")) << C;
      EXPECT_EQ(Text.count("L_second:"), Shared ? 1u : 0u) << C;
    }
    EXPECT_EQ(Text.count("L_first"), 0u) << C;
    EXPECT_EQ(Text.count("__builtin_trap()"), 3u) << C;
    EXPECT_EQ(Text.count("observe(8, "), 1u) << C;
    EXPECT_EQ(Text.count("observe(9, "), 1u) << C;
    const auto First = C.find("observe(8, ");
    const auto Second = C.find("observe(9, ");
    EXPECT_LT(C.find("n < 2"), First) << C;
    EXPECT_LT(First, C.find("seed != 1", First)) << C;
    EXPECT_LT(C.find("seed != 1", First), C.find(" = n;", First)) << C;
    EXPECT_LT(C.find(" = n;", First), Second) << C;
    EXPECT_NE(C.find(" = seed;", Second), std::string::npos) << C;
    checkAddresses(IR, Image, {"first"}, 2, "seed != 1", 1, true, {}, &Debug);

    // No unavailable read may run on a live path.
    auto H = harness(R"(
      if (n < 7) continue;
      BYPASS
      if (n > 9) {
        if (n > 17) expect(1, n+1);
        for (int i = 5; i >= 0; --i)
          if (!i || n > 11 + i) expect(i+2, n);
      }
      expect(14, seed);
      expected = n > 9 ? n + 1 : seed;
    )");
    replaceAll(H, "BYPASS", Shared ? "if (n < 10) continue;" : "");
    H += R"(
uint32_t live(uint32_t x) { return x + 1; }
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  };
  for (bool Shared : {false, true}) {
    Check(Shared, false);
    Check(Shared, true);
  }
}

TEST(LLVMCImageRegions, APrivateReadCanLeaveTheOtherArmInPlace) {
  // The live path already falls into join. Each read must remain
  // under its test, with its own copy on the way to that same join.
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    auto IR = guardedReadProgram("i32", "", R"(  %result = phi i32
    [ %n, %first ], [ %seed, %second ], [ %seed, %start ], [ %v, %s0 ])");
    replaceAll(IR, "label %join, label %start", R"(label %split, label %start
split:
  %bad = call i32 @missing()
  call void @observe(i32 10, i32 %bad)
  %pick = icmp ult i32 %n, 2
  br i1 %pick, label %first, label %second
first:
  %one = call i32 @missing()
  call void @observe(i32 8, i32 %one)
  br label %join
second:
  %two = call i32 @missing()
  call void @observe(i32 9, i32 %two)
  br label %join)");
    if (Reverse)
      replaceAll(IR, "label %first, label %second",
                 "label %second, label %first");
    replaceAll(IR, "ret i32 %seed", "ret i32 %result");
    neverd::BinaryImage Image;
    ExerciseSymbols Debug;
    const auto C = emit(IR, &Image, &Debug);
    const llvm::StringRef Text(C);
    EXPECT_LE(Text.count("goto "), 3u) << C;
    EXPECT_FALSE(Text.contains("L_first:")) << C;
    EXPECT_FALSE(Text.contains("L_second:")) << C;
    EXPECT_EQ(Text.count("__builtin_trap()"), 3u) << C;
    EXPECT_EQ(Text.count("observe(8, "), 1u) << C;
    EXPECT_EQ(Text.count("observe(9, "), 1u) << C;
    for (bool First : {false, true}) {
      const auto At = C.find(First ? "observe(8, " : "observe(9, ");
      const auto Copy = C.find(First ? " = n;" : " = seed;", At);
      EXPECT_LT(At, Copy) << C;
      EXPECT_LT(Copy, C.find("goto L_join;", At)) << C;
    }
    auto H = harness(R"(
      if (n < 7) continue;
      if (n > 9) {
        if (n > 17) expect(1, n+1);
        for (int i = 5; i >= 0; --i)
          if (!i || n > 11 + i) expect(i+2, n);
      }
      expect(14, seed);
      expected = n > 9 ? n + 1 : seed;
    )");
    H += R"(
uint32_t live(uint32_t x) { return x + 1; }
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, APlacedJoinDoesNotForceBothArmsToJump) {
  // The normal path already fell into join. At first, invert the
  // decision so its other arm can fall through to second. Keep the
  // two edge transfers and both potentially failing reads in place.
  enum class Tail { Copy, Work, Return };
  for (auto Exit : {Tail::Copy, Tail::Work, Tail::Return}) {
    SCOPED_TRACE(static_cast<int>(Exit));
    auto IR = guardedReadProgram("i32", "", R"(  %result = phi i32
    [ %n, %first ], [ %seed, %second ], [ %seed, %start ], [ %v, %s0 ])");
    replaceAll(IR, "label %join, label %start", R"(label %first, label %start
first:
  %one = call i32 @missing()
  call void @observe(i32 8, i32 %one)
  %again = icmp eq i32 %n, 1
  br i1 %again, label %second, label %join
second:
  %two = call i32 @missing()
  call void @observe(i32 9, i32 %two)
  br label %join)");
    replaceAll(IR, "ret i32 %seed", "ret i32 %result");
    if (Exit != Tail::Copy) {
      // Only the edge away from second can run the extra call.
      replaceAll(IR, "label %second, label %join", R"(label %second, label %work
work:
  call void @observe(i32 10, i32 %n)
  TAIL)");
      replaceAll(IR, "TAIL",
                 Exit == Tail::Work ? "br label %join" : "ret i32 %n");
      replaceAll(IR, "[ %n, %first ], ",
                 Exit == Tail::Work ? "[ %n, %work ], " : "");
    }
    neverd::BinaryImage Image;
    ExerciseSymbols Debug;
    const auto C = emit(IR, &Image, &Debug);
    EXPECT_LE(llvm::StringRef(C).count("goto "), Exit == Tail::Return ? 2u : 3u)
        << C;
    EXPECT_EQ(llvm::StringRef(C).count("observe(10, "),
              Exit == Tail::Copy ? 0u : 1u)
        << C;
    EXPECT_EQ(llvm::StringRef(C).count("__builtin_trap()"), 2u) << C;
    auto H = harness(R"(
      if (n < 7) continue;
      if (n > 9) {
        if (n > 17) expect(1, n+1);
        for (int i = 5; i >= 0; --i)
          if (!i || n > 11 + i) expect(i+2, n);
      }
      expect(14,seed);
      expected = n > 9 ? n+1 : seed;
  )");
    H += R"(
uint32_t live(uint32_t x) { return x + 1; }
uint32_t missing(void) { __builtin_trap(); }
)";
    runOracle(IR, C, H);
  }
}

TEST(LLVMCImageRegions, SimpleDebugEntriesKeepTheirSharedPhiEdges) {
  ExerciseSymbols Debug;
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %odd = trunc i32 %seed to i1
  br i1 %odd, label %left, label %right
left:
  call void @observe(i32 1, i32 %n)
  %small = icmp ult i32 %n, 17
  br i1 %small, label %both, label %one
right:
  call void @observe(i32 2, i32 %seed)
  %large = icmp ugt i32 %n, 53
  br i1 %large, label %one, label %both
both:
  %v = phi i32 [%seed, %left], [%n, %right]
  call void @observe(i32 3, i32 %v)
  ret i32 %v
one:
  %w = phi i32 [%n, %left], [%seed, %right]
  call void @observe(i32 4, i32 %w)
  ret i32 %w
})";
  neverd::BinaryImage Image;
  for (bool Typed : {false, true}) {
    SCOPED_TRACE(Typed);
    Debug.Typed = Typed;
    const auto C = emit(IR, &Image, &Debug);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    runOracle(IR, C, harness(R"(
      if (seed & 1) {
        expect(1, n);
        if (n < 17) { expected = seed; expect(3, seed); }
        else { expected = n; expect(4, n); }
      } else {
        expect(2, seed);
        if (n > 53) { expected = seed; expect(4, seed); }
        else { expected = n; expect(3, n); }
      }
)"));
  }
}

TEST(LLVMCImageRegions, SwitchKeepsSharedCasesAndTheReturningEdge) {
  const std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %key = and i32 %n, 7
  %early = icmp ult i32 %key, 2
  br i1 %early, label %left, label %dispatch
dispatch:
  switch i32 %key, label %default [
    i32 2, label %right
    i32 3, label %done
    i32 5, label %right
  ]
right:
  call void @observe(i32 1, i32 %seed)
  br label %done
left:
  call void @observe(i32 2, i32 %key)
  br label %done
default:
  call void @observe(i32 3, i32 %n)
  br label %done
done:
  %result = phi i32 [%key, %left], [%seed, %right], [99, %dispatch], [%n, %default]
  ret i32 %result
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_NE(C.find("case 2ULL: case 5ULL: {"), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("case "), 3u) << C;
  EXPECT_NE(C.find("switch ("), std::string::npos) << C;
  EXPECT_NE(C.find("return seed;"), std::string::npos) << C;
  EXPECT_NE(C.find("return n;"), std::string::npos) << C;
  EXPECT_NE(C.find("return 99;"), std::string::npos) << C;
  EXPECT_EQ(C.find("uint32_t result"), std::string::npos) << C;
  checkAddresses(IR, Image, {"done"}, 2, "return ", 4);
  const std::string Expected = R"(
      uint32_t k = n & 7;
      if (k < 2) { expect(2, k); expected = k; }
      else if (k == 2 || k == 5) { expect(1, seed); expected = seed; }
      else if (k == 3) expected = 99;
      else { expect(3, n); expected = n; }
)";
  runOracle(IR, C, harness(Expected));

  // A use at the join must observe the selected value before the return.
  std::string Joined = IR;
  replaceAll(Joined, "ret i32 %result",
             "call void @observe(i32 4, i32 %result)\n  ret i32 %result");
  const auto Shared = emit(Joined, &Image);
  runOracle(Joined, Shared, harness(Expected + "expect(4, expected);"));
}

TEST(LLVMCImageRegions, SwitchRetriesPublishTheSelectedReturn) {
  // One case retries immediately, another can leave before the update.
  // The loop exit publishes a value to the return shared with the bypass.
  const std::string Input = R"(
declare void @observe(i32, i32)
define i64 @exercise(i32 %seed, i32 %n) {
entry:
  %empty = icmp eq i32 %n, 0
  br i1 %empty, label %done, label %head
head:
  %v = phi i32 [%n, %entry], [%rest, %skip], [%rest, %work]
  %sum = phi i32 [%seed, %entry], [%sum, %skip], [%updated, %work]
  %rest = lshr i32 %v, 2
  %tag = and i32 %v, 3
  switch i32 %tag, label %invalid [
    i32 0, label %skip
    i32 1, label %work
    i32 2, label %check
    i32 3, label %work
  ]
invalid:
  unreachable
skip:
  call void @observe(i32 1, i32 %v)
  br label %head
check:
  %bit = and i32 %sum, 16
  %stop = icmp ne i32 %bit, 0
  br i1 %stop, label %leave, label %work
work:
  %updated = add i32 %sum, %tag
  call void @observe(i32 2, i32 %updated)
  %more = icmp ne i32 %rest, 0
  br i1 %more, label %head, label %leave
leave:
  %value = phi i32 [%sum, %check], [%updated, %work]
  %out = zext i32 %value to i64
  br label %done
done:
  %result = phi i64 [0, %entry], [%out, %leave]
  ret i64 %result
})";
  neverd::BinaryImage Image;
  for (bool Wide : {true, false}) {
    SCOPED_TRACE(Wide);
    auto IR = Input;
    if (!Wide) {
      replaceAll(IR, "zext i32 %value to i64", "add i32 %value, 7");
      replaceAll(IR, "i64", "i32");
    }
    const auto C = emit(IR, &Image);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_NE(C.find("switch ("), std::string::npos) << C;
    EXPECT_NE(C.find("continue;"), std::string::npos) << C;
    std::string Body = R"(
      uint32_t sum = seed;
      for (uint32_t v = n; v; v >>= 2) {
        uint32_t tag = v & 3;
        if (!tag) { expect(1, v); continue; }
        if (tag == 2 && (sum & 16)) break;
        sum += tag; expect(2, sum);
      }
    )";
    Body += Wide ? "expected = n ? sum : 0;" : "expected = n ? sum + 7u : 0;";
    runOracle(IR, C, harness(Body, Wide));
  }
}

TEST(LLVMCImageRegions, SparseReturnSwitchCoversTheUnsignedDomain) {
  const std::string Input = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %low = icmp ult i32 %seed, -2147483648
  br i1 %low, label %small, label %large
small:
  switch i32 %seed, label %otherwise [
    i32 0, label %zero
    i32 7, label %seven
  ]
zero:
  br label %done
seven:
  br label %done
otherwise:
  br label %done
large:
  %last = icmp eq i32 %seed, -1
  %pick = select i1 %last, i32 1, i32 99
  %sign = icmp eq i32 %seed, -2147483648
  %upper = select i1 %sign, i32 2, i32 %pick
  br label %done
done:
  %value = phi i32 [11, %zero], [4, %seven], [99, %otherwise], [%upper, %large]
  ret i32 %value
})";
  for (bool WithCall : {false, true}) {
    std::string IR = Input;
    if (WithCall)
      replaceAll(IR, "large:\n",
                 "large:\n  call void @observe(i32 1, i32 %seed)\n");
    neverd::BinaryImage Image;
    const auto C = emit(IR, &Image);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    if (!WithCall) {
      EXPECT_EQ(llvm::StringRef(C).count("switch ("), 1u) << C;
      EXPECT_EQ(llvm::StringRef(C).count("case "), 4u) << C;
      EXPECT_EQ(C.find(" ? "), std::string::npos) << C;
      // The small switch owns two literal returns. It cannot own
      // the default: the selects above the split also return 99.
      checkAddresses(IR, Image, {"small"}, 1, "case 0x0:", 1);
      checkAddresses(IR, Image, {"small"}, 1, "case 0x7:", 1);
      checkAddresses(IR, Image, {"small"}, 1, "default:", 1,
                     /*Expected=*/false);
      // The outer select returns both upper cases, but its nested
      // input only supplies the last one. Neither owns the fallback.
      checkAddresses(IR, Image, {"large"}, 1, "case 0xFFFFFFFF:", 1, true,
                     "upper");
      checkAddresses(IR, Image, {"large"}, 1, "case 0xFFFFFFFF:", 1, true,
                     "pick");
      checkAddresses(IR, Image, {"large"}, 1, "case 0x80000000:", 1, true,
                     "upper");
      checkAddresses(IR, Image, {"large"}, 1, "case 0x80000000:", 1, false,
                     "pick");
      checkAddresses(IR, Image, {"large"}, 1, "default:", 1, false, "upper");
      // LLVM's new same-sign promise is valid on this path. Keep it out
      // of the runtime fixture: the system clang may predate the spelling.
      auto SameSign = IR;
      replaceAll(SameSign, "icmp eq i32 %seed, -1",
                 "icmp samesign eq i32 %seed, -1");
      EXPECT_EQ(emit(SameSign, &Image), C);
      replaceAll(SameSign, "samesign eq i32 %seed, -1",
                 "samesign eq i32 %seed, 3");
      EXPECT_NE(emit(SameSign, &Image).find(" ? "), std::string::npos);
    }
    auto Oracle = harness(R"(
      if (OBSERVE && seed >= 0x80000000u) expect(1,seed);
      expected = seed==0 ? 11 : seed==7 ? 4 : seed==0x80000000u ? 2 :
                 seed==UINT32_MAX ? 1 : 99;
)");
    replaceAll(Oracle, "OBSERVE", WithCall ? "1" : "0");
    replaceAll(Oracle, "trace=expected_trace=", R"(
      if (sample==2) seed=7;
      if (sample==3) seed=0x80000000u;
      if (sample==4) seed=0x7fffffffu;
      trace=expected_trace=)");
    runOracle(IR, C, Oracle);
  }
}

TEST(LLVMCImageRegions, SharedFinishRunsOnceAfterTheFirstFailedCheck) {
  std::string IR = R"(
declare void @observe(i32, i32)
define i32 @exercise(i32 %seed, i32 %n) {
entry:
  %bound = and i32 %n, 15
  br label %step0
)";
  std::string Incoming;
  for (unsigned I = 0; I < 12; ++I) {
    const std::string N = std::to_string(I);
    IR += "step" + N + ":\n  call void @observe(i32 1, i32 " + N +
          ")\n  %stop" + N + " = icmp eq i32 %bound, " + N + "\n  br i1 %stop" +
          N + ", label %finish, label %step" + std::to_string(I + 1) + "\n";
    Incoming += "[" + N + ", %step" + N + "], ";
  }
  IR += "step12:\n  br label %finish\nfinish:\n  %i = phi i32 " + Incoming +
        R"([12, %step12]
  call void @observe(i32 2, i32 %i)
  ret i32 %i
})";
  neverd::BinaryImage Image;
  const auto C = emit(IR, &Image);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(C.find("                    if ("), std::string::npos) << C;
  runOracle(IR, C, harness(R"(
      uint32_t i=0;
      for (; i<12; ++i) {
        expect(1, i);
        if (i == (n & 15)) break;
      }
      expect(2, i); expected = i;
)"));
}
} // namespace

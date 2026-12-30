// A value that every way into a block computes alike, in a source view's IR.
#include "gtest/gtest.h"

#include "neverd/pass/ir/simplify/EqualMergePass.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <string>

using namespace neverd;

namespace {

struct Parsed {
  llvm::LLVMContext Context;
  std::unique_ptr<llvm::Module> Module;

  explicit Parsed(const std::string &Text) {
    llvm::SMDiagnostic Error;
    Module = llvm::parseAssemblyString(Text, Error, Context);
    if (!Module) {
      std::string Message;
      llvm::raw_string_ostream OS(Message);
      Error.print("merges", OS);
      ADD_FAILURE() << Message;
    }
  }

  llvm::Function &function() { return *Module->getFunction("f"); }

  bool fold() {
    const bool Changed = EqualMergePass::fold(function());
    EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs())) << text();
    return Changed;
  }

  std::string text() {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    function().print(OS);
    return Text;
  }

  unsigned merges() {
    unsigned Count = 0;
    for (const llvm::Instruction &I : llvm::instructions(function()))
      Count += llvm::isa<llvm::PHINode>(I);
    return Count;
  }

  /// The block \p Name, each instruction on a line.
  std::string block(llvm::StringRef Name) {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    for (const llvm::BasicBlock &Block : function())
      if (Block.getName() == Name)
        for (const llvm::Instruction &I : Block) {
          std::string Line;
          llvm::raw_string_ostream(Line) << I;
          OS << llvm::StringRef(Line).trim() << "\n";
        }
    return Text;
  }
};

/// A function whose two ways end in \p Left and \p Right, with \p Behind where
/// they meet.
std::string twoWays(const std::string &Left, const std::string &Right,
                    const std::string &Behind) {
  return R"(
    declare void @use(i64)
    declare ptr @find(ptr)
    define i64 @f(ptr %p, i64 %i, i64 %j, i1 %c) {
    entry:
      br i1 %c, label %left, label %right
    left:
      )" +
         Left +
         R"(
      br label %join
    right:
      )" +
         Right +
         R"(
      br label %join
    join:
      )" +
         Behind + "\n    }\n";
}

TEST(EqualMergePass, WhatEachWayComputesIsComputedBehindThem) {
  // It promises what both copies did, and no more.
  Parsed Once(twoWays("%near = getelementptr inbounds nuw i8, ptr %p, i64 8",
                      "%far = getelementptr nuw i8, ptr %p, i64 8",
                      R"(%at = phi ptr [ %near, %left ], [ %far, %right ]
                         %v = load i64, ptr %at, align 8
                         ret i64 %v)"));
  EXPECT_TRUE(Once.fold());
  EXPECT_EQ(Once.block("join"), "%near = getelementptr nuw i8, ptr %p, i64 8\n"
                                "%v = load i64, ptr %near, align 8\n"
                                "ret i64 %v\n");
  EXPECT_EQ(Once.block("left"), "br label %join\n");
  EXPECT_EQ(Once.block("right"), "br label %join\n");
  EXPECT_FALSE(Once.fold());
}

TEST(EqualMergePass, WhatOneCopyAloneToldIsForgotten) {
  Parsed Told(twoWays("%near = select i1 %c, i64 %i, i64 %j, !unpredictable !0",
                      "%far = select i1 %c, i64 %i, i64 %j",
                      R"(%v = phi i64 [ %near, %left ], [ %far, %right ]
                         ret i64 %v)") +
              "!0 = !{}\n");
  EXPECT_TRUE(Told.fold());
  EXPECT_EQ(Told.block("join"), "%near = select i1 %c, i64 %i, i64 %j\n"
                                "ret i64 %near\n");
}

TEST(EqualMergePass, OneValueOnEveryWayNeedsNoMerge) {
  Parsed Same(twoWays("call void @use(i64 1)", "",
                      R"(%v = phi i64 [ %i, %left ], [ %i, %right ]
                         ret i64 %v)"));
  EXPECT_TRUE(Same.fold());
  EXPECT_EQ(Same.block("join"), "ret i64 %i\n");
}

TEST(EqualMergePass, ACopyItsWayReadsStays) {
  Parsed Read(twoWays("%near = add nsw i64 %i, 1\n call void @use(i64 %near)",
                      "%far = add nsw i64 %i, 1",
                      R"(%next = phi i64 [ %near, %left ], [ %far, %right ]
                         ret i64 %next)"));
  EXPECT_TRUE(Read.fold());
  EXPECT_EQ(Read.merges(), 0u);
  EXPECT_EQ(Read.block("left"), "%near = add nsw i64 %i, 1\n"
                                "call void @use(i64 %near)\n"
                                "br label %join\n");
  EXPECT_EQ(Read.block("right"), "br label %join\n");
}

TEST(EqualMergePass, AnAddressIsComputedWithItsIndex) {
  const auto Element = [](const std::string &Way, const std::string &Step) {
    return "%" + Way + ".next = add i64 %i, " + Step + "\n%" + Way +
           ".scaled = shl i64 %" + Way + ".next, 3\n%" + Way +
           ".at = getelementptr i8, ptr %p, i64 %" + Way + ".scaled";
  };
  const std::string Behind =
      R"(%at = phi ptr [ %left.at, %left ], [ %right.at, %right ]
         %v = load i64, ptr %at, align 8
         ret i64 %v)";
  Parsed Same(twoWays(Element("left", "1"), Element("right", "1"), Behind));
  EXPECT_TRUE(Same.fold());
  EXPECT_EQ(Same.block("join"),
            "%left.next = add i64 %i, 1\n"
            "%left.scaled = shl i64 %left.next, 3\n"
            "%left.at = getelementptr i8, ptr %p, i64 %left.scaled\n"
            "%v = load i64, ptr %left.at, align 8\n"
            "ret i64 %v\n");
  EXPECT_EQ(Same.block("right"), "br label %join\n");
  Parsed Other(twoWays(Element("left", "1"), Element("right", "2"), Behind));
  EXPECT_FALSE(Other.fold());
}

TEST(EqualMergePass, WhatAWayDecidesStaysOnIt) {
  // Memory may change between the ways and where they meet, a call may answer
  // otherwise, and each freeze chooses for itself.
  for (const auto &[Left, Right] :
       {std::pair("load i64, ptr %p, align 8", "load i64, ptr %p, align 8"),
        std::pair("freeze i64 %i", "freeze i64 %i"),
        std::pair("add i64 %i, 1", "add i64 %j, 1"),
        std::pair("add i64 %i, 1", "sub i64 %i, 1"),
        std::pair("select i1 %c, i64 %i, i64 %j",
                  "select i1 %c, i64 %j, i64 %i")}) {
    Parsed Stays(twoWays(std::string("%near = ") + Left,
                         std::string("%far = ") + Right,
                         R"(%v = phi i64 [ %near, %left ], [ %far, %right ]
                            ret i64 %v)"));
    const std::string Before = Stays.text();
    EXPECT_FALSE(Stays.fold()) << Left;
    EXPECT_EQ(Stays.text(), Before);
  }
  for (const auto &[Left, Right] :
       {std::pair("call ptr @find(ptr %p)", "call ptr @find(ptr %p)"),
        std::pair("getelementptr i8, ptr %p, i64 %i",
                  "getelementptr i64, ptr %p, i64 %i")}) {
    Parsed Found(twoWays(std::string("%near = ") + Left,
                         std::string("%far = ") + Right,
                         R"(%at = phi ptr [ %near, %left ], [ %far, %right ]
                            %v = load i64, ptr %at, align 8
                            ret i64 %v)"));
    EXPECT_FALSE(Found.fold()) << Left;
  }
  Parsed Known(twoWays("%near = add i64 %i, 1", "",
                       R"(%v = phi i64 [ %near, %left ], [ 1, %right ]
                          ret i64 %v)"));
  EXPECT_FALSE(Known.fold());
}

TEST(EqualMergePass, ALoopComputesWhatItsHeadMerged) {
  // The loop's own copies are the first instructions behind its merges.
  Parsed Loop(R"(
    define i64 @f(ptr %p, i64 %i) {
    entry:
      %first = getelementptr i8, ptr %p, i64 8
      %limit = add i64 %i, 5
      br label %loop
    loop:
      %at = phi ptr [ %first, %entry ], [ %again, %loop ]
      %end = phi i64 [ %limit, %entry ], [ %more, %loop ]
      %k = phi i64 [ 0, %entry ], [ %step, %loop ]
      %again = getelementptr i8, ptr %p, i64 8
      %more = add i64 %i, 5
      %v = load volatile i64, ptr %at, align 8
      %step = add i64 %k, %v
      %done = icmp ugt i64 %step, %end
      br i1 %done, label %exit, label %loop
    exit:
      ret i64 %step
    }
  )");
  EXPECT_TRUE(Loop.fold());
  EXPECT_EQ(Loop.merges(), 1u) << Loop.text();
  EXPECT_EQ(Loop.block("entry"), "br label %loop\n");
}

TEST(EqualMergePass, APadKeepsItsMerge) {
  Parsed Pad(R"(
    declare void @may()
    declare i32 @personality(...)
    define i64 @f(i64 %i) personality ptr @personality {
    entry:
      %near = add i64 %i, 1
      invoke void @may() to label %second unwind label %pad
    second:
      %far = add i64 %i, 1
      invoke void @may() to label %exit unwind label %pad
    exit:
      ret i64 0
    pad:
      %v = phi i64 [ %near, %entry ], [ %far, %second ]
      %caught = landingpad { ptr, i32 } catch ptr null
      ret i64 %v
    }
  )");
  EXPECT_FALSE(Pad.fold());
}

TEST(EqualMergePass, ASourceViewMergesNoCopiesOfAnAddress) {
  // The way that has not computed the address gets a copy, for the machine's
  // sake.
  const std::string Text = R"(
    declare void @use(i64)
    declare void @other()
    define i64 @f(i64 %p, i1 %c) {
    entry:
      br i1 %c, label %left, label %right
    left:
      %near = add i64 %p, 8
      %near.at = inttoptr i64 %near to ptr
      %read = load volatile i64, ptr %near.at, align 8
      call void @use(i64 %read)
      br label %join
    right:
      call void @other()
      br label %join
    join:
      %far = add i64 %p, 8
      %far.at = inttoptr i64 %far to ptr
      %v = load volatile i64, ptr %far.at, align 8
      ret i64 %v
    }
  )";
  Parsed Machine(Text);
  Pipeline::optimizeModule(*Machine.Module);
  EXPECT_NE(Machine.merges(), 0u) << Machine.text();
  Parsed View(Text);
  Pipeline::optimizeOrPromoteModule(*View.Module);
  EXPECT_EQ(View.merges(), 0u) << View.text();
}

} // namespace

//===- SEHHoldTests.cpp - Where a held __try leads to its handler ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The C for Clang keeps in memory what an `__except` needs from before its
/// `__try` with a call that begins the `__try` and with edges to the handler
/// on every way that leaves without one (COFFSEHHolds.h). These are the
/// places the edges go to, told from the text of a definition, what is
/// refused, and the words such a definition begins with.
///
//===----------------------------------------------------------------------===//

#include "COFFSEHHolds.h"
#include "COFFSEHTransfer.h"
#include "CSourceRecorder.h"
#include "X86/X64GeneralRegisters.h"
#include "gtest/gtest.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"

#include <optional>
#include <string>
#include <vector>

namespace {

using namespace neverd;
using c_stub::PrintedDefinition;

constexpr llvm::StringLiteral Head = "void f(void) {\n";
constexpr llvm::StringLiteral Tail = "}\n";
constexpr llvm::StringLiteral None = "no certain place";

/// \p Body, which is a function's, with the edges its holds need, each
/// written `EDGE;` here. \p Numbered puts in those too that 32-bit x86 needs.
/// It calls the \p Routines.
std::string withEdges(llvm::StringRef Body, bool Numbered = false,
                      const llvm::StringSet<> *Routines = nullptr) {
  const std::string Text = (Head + Body + Tail).str();
  const auto Printed = PrintedDefinition::read(Text);
  std::optional<size_t> NumberedFrom;
  if (Numbered)
    NumberedFrom = 0;
  const auto Edges =
      Printed ? c_stub::placeSEHEdges(Text, *Printed, Routines, NumberedFrom)
              : std::nullopt;
  if (!Edges)
    return None.str();
  std::string With = Text;
  for (const c_stub::TextInsertion &Edge : llvm::reverse(Edges->Insertions))
    With.insert(Edge.At, Edge.Text);
  With = With.substr(Head.size(), With.size() - Head.size() - Tail.size());
  constexpr llvm::StringLiteral Spelled = "__neverd_seh_edge()";
  for (size_t At = 0; (At = With.find(Spelled, At)) != std::string::npos;)
    With.replace(At, Spelled.size(), "EDGE");
  return With;
}

/// A `__try` that begins with a hold around \p Body, with an empty handler.
std::string held(llvm::StringRef Body) {
  return ("    __try {\n        __neverd_seh_hold();\n" + Body +
          "    } __except (1) {\n    }\n")
      .str();
}

/// Check that the held `__try` around \p Body becomes the one around \p With.
void expectEdges(llvm::StringRef Body, llvm::StringRef With) {
  EXPECT_EQ(withEdges(held(Body)), held(With)) << Body.str();
}
void expectNoEdge(llvm::StringRef Body) { expectEdges(Body, Body); }
void expectNoPlace(llvm::StringRef Body) {
  EXPECT_EQ(withEdges(held(Body)), None) << Body.str();
}

// --- Ways out ---

TEST(SEHHolds, TheEndOfTheTryLeadsToTheHandlerItself) {
  expectNoEdge("        g = *p;\n");
  expectNoEdge("        g = *p;\n        __leave;\n");
}

TEST(SEHHolds, AReturnNeedsAnEdgeBeforeIt) {
  expectEdges("        g = *p;\n        return;\n",
              "        g = *p;\n        EDGE;\n        return;\n");
  expectEdges("        return (uint32_t)v1 + 4;\n",
              "        EDGE;\n        return (uint32_t)v1 + 4;\n");
  expectEdges("        return (char *)(uintptr_t)v1;\n",
              "        EDGE;\n        return (char *)(uintptr_t)v1;\n");
  expectEdges("        return v1 * 8;\n",
              "        EDGE;\n        return v1 * 8;\n");
}

TEST(SEHHolds, WhatAReturnComputesMustNotFault) {
  // It would behind the last edge.
  expectNoPlace("        return *p;\n");
  expectNoPlace("        return a ? *p : 1;\n");
  expectNoPlace("        return p[1];\n");
  expectNoPlace("        return p->next;\n");
  expectNoPlace("        return a / b;\n");
  expectNoPlace("        return a % b;\n");
  expectNoPlace("        return work(1);\n");
  // What a block in an expression runs is not read.
  expectNoPlace("        return ({ 1; });\n");
}

TEST(SEHHolds, AJumpOnwardStaysInTheTry) {
  expectNoEdge("        if (a) {\n            goto L1;\n        }\n"
               "        g = *p;\n    L1:\n        g = 2;\n");
}

TEST(SEHHolds, AJumpBackOrOutNeedsAnEdge) {
  expectEdges("    L1:\n        g = *p;\n        goto L1;\n",
              "    L1:\n        g = *p;\n        EDGE;\n        goto L1;\n");
  // The label lies behind the `__try`.
  const std::string Behind = "    L2:\n    g = 3;\n";
  EXPECT_EQ(withEdges(held("        g = *p;\n        goto L2;\n") + Behind),
            held("        g = *p;\n        EDGE;\n        goto L2;\n") +
                Behind);
  // A call that stays is an edge itself.
  const std::string Called =
      held("        work(*p);\n        goto L2;\n") + Behind;
  EXPECT_EQ(withEdges(Called), Called);
}

TEST(SEHHolds, AMarkInTheBlanksOfALineIsNone) {
  // An edge stands as far in as what it goes before.
  const std::string Mark = "\x1eND:7:0B\x1f";
  ASSERT_EQ(CSourceRecorder::markLength(Mark), Mark.size());
  expectEdges("    " + Mark + "    return;\n",
              "        EDGE;\n    " + Mark + "    return;\n");
  // What ended before has no part in the edge, and what begins has one.
  const std::string End = "\x1eND:7:0E\x1f";
  EXPECT_EQ(CSourceRecorder::endMarksLength(End + End + Mark), 2 * End.size());
  EXPECT_EQ(CSourceRecorder::endMarksLength(Mark + End), 0u);
  expectEdges("        g = 1;\n" + End + Mark + "        return;\n" + End,
              "        g = 1;\n" + End + "        EDGE;\n" + Mark +
                  "        return;\n" + End);
}

TEST(SEHHolds, AStatementAnotherOneRunsGetsBraces) {
  const std::string Behind = "    L2:\n    g = 3;\n";
  EXPECT_EQ(
      withEdges(held("        if (a) goto L2;\n        g = *p;\n") + Behind),
      held("        if (a) { EDGE; goto L2; }\n        g = *p;\n") + Behind);
  expectEdges("        if (a) return; else g = *p;\n",
              "        if (a) { EDGE; return; } else g = *p;\n");
  expectEdges("        if (a) { return; }\n",
              "        if (a) { EDGE; return; }\n");
}

TEST(SEHHolds, ABreakLeavesOnlyWhatLiesInTheTry) {
  expectNoEdge("        switch (a) {\n        case 1:\n            g = *p;\n"
               "            break;\n        default:\n            break;\n"
               "        }\n");
  // The loop is around the `__try`.
  const auto Loop = [](llvm::StringRef Try) {
    return ("    while (1) {\n" + Try + "    }\n").str();
  };
  EXPECT_EQ(withEdges(Loop(held("        g = *p;\n        break;\n"))),
            Loop(held("        g = *p;\n        EDGE;\n        break;\n")));
  EXPECT_EQ(withEdges(Loop(held("        g = *p;\n        continue;\n"))),
            Loop(held("        g = *p;\n        EDGE;\n        continue;\n")));
  // A switch in the `__try` takes the break and leaves the continue.
  EXPECT_EQ(withEdges(Loop(held("        switch (a) {\n        case 1:\n"
                                "            break;\n        case 2:\n"
                                "            continue;\n        }\n"))),
            Loop(held("        switch (a) {\n        case 1:\n"
                      "            break;\n        case 2:\n"
                      "            EDGE;\n            continue;\n"
                      "        }\n")));
  // A call that stays is an edge itself.
  const std::string Called = Loop(held("        work(*p);\n        break;\n"));
  EXPECT_EQ(withEdges(Called), Called);
  // The loop in one `__try` is around another one in it.
  const auto Inner = [](llvm::StringRef Edge) {
    return ("            __try {\n                __neverd_seh_hold();\n"
            "                g = *p;\n" +
            Edge +
            "                break;\n            } __except (1) {\n"
            "            }\n        }\n")
        .str();
  };
  expectEdges("        while (a) {\n" + Inner(""),
              "        while (a) {\n            EDGE;\n" +
                  Inner("                EDGE;\n"));
}

// --- Loops ---

TEST(SEHHolds, EveryLoopHasAnEdge) {
  expectEdges("        while (a) {\n            g = *p;\n        }\n",
              "        while (a) {\n            EDGE;\n"
              "            g = *p;\n        }\n");
  expectEdges("        for (;;) {\n            g = *p;\n        }\n",
              "        for (;;) {\n            EDGE;\n"
              "            g = *p;\n        }\n");
  expectEdges("        do {\n            g = *p;\n        } while (a);\n",
              "        do {\n            EDGE;\n"
              "            g = *p;\n        } while (a);\n");
  expectEdges("        while (*p) ;\n", "        while (*p) { EDGE; ; }\n");
  expectEdges("        while (a) a = *p;\n",
              "        while (a) { EDGE; a = *p; }\n");
}

TEST(SEHHolds, OneRoundIsNoLoop) {
  expectNoEdge("        do {\n            g = *p;\n        } while (0);\n");
}

TEST(SEHHolds, ALoopInsideKeepsItsJumps) {
  expectEdges("        while (a) {\n            if (*p) break;\n"
              "            if (*q) continue;\n        }\n",
              "        while (a) {\n            EDGE;\n"
              "            if (*p) break;\n"
              "            if (*q) continue;\n        }\n");
}

// --- What control does not come back from ---

TEST(SEHHolds, NothingLeadsOnFromATrap) {
  expectEdges("        g = *p;\n        __builtin_trap();\n",
              "        g = *p;\n        EDGE;\n"
              "        __builtin_trap();\n");
  expectEdges("        g = *p;\n        __fastfail(7);\n",
              "        g = *p;\n        EDGE;\n        __fastfail(7);\n");
  expectEdges("        g = a ? 1 : (__builtin_trap(), 0);\n",
              "        g = a ? 1 : ((EDGE, __builtin_trap()), 0);\n");
  expectEdges("        if (__builtin_trap(), a) g = 1;\n",
              "        if ((EDGE, __builtin_trap()), a) g = 1;\n");
  expectEdges("        return (__builtin_trap(), 0);\n",
              "        EDGE;\n"
              "        return ((EDGE, __builtin_trap()), 0);\n");
  for (const llvm::StringRef Ends :
       {"__assume(0);", "__builtin_unreachable();",
        "__builtin_verbose_trap(\"a\", \"b\");", "__ud2();"})
    expectEdges(
        ("        g = *p;\n        " + Ends + "\n").str(),
        ("        g = *p;\n        EDGE;\n        " + Ends + "\n").str());
  // Nor from one in what a statement tests.
  expectEdges("        switch (__builtin_trap(), a) {\n        }\n",
              "        switch ((EDGE, __builtin_trap()), a) {\n        }\n");
  expectEdges("        while (__builtin_trap(), a) {\n        }\n",
              "        while ((EDGE, __builtin_trap()), a) {\n"
              "            EDGE;\n        }\n");
  expectEdges("        do {\n        } while (__builtin_trap(), a);\n",
              "        do {\n            EDGE;\n"
              "        } while ((EDGE, __builtin_trap()), a);\n");
  // There is no place before a statement that another one runs.
  expectEdges("        if (a) __builtin_trap();\n",
              "        if (a) (EDGE, __builtin_trap());\n");
}

// --- Calls ---

TEST(SEHHolds, ACallThatStaysIsAWayToTheHandler) {
  expectNoEdge("        work(*p);\n        return;\n");
  expectNoEdge("        work(1);\n        __builtin_unreachable();\n");
}

TEST(SEHHolds, NotEachCallStays) {
  for (const llvm::StringRef Call :
       {"memcpy(p, q, 8);", "_InterlockedAdd(p, 1);", "NEVERD_COPY(p, q);",
        "neverd_fill(p);", "__movsb(p, q, 8);", "g = work(1);",
        "work(1), g = *q;"})
    expectEdges(
        ("        " + Call + "\n        return;\n").str(),
        ("        " + Call + "\n        EDGE;\n        return;\n").str());
}

TEST(SEHHolds, AnotherWayMayComeWithoutTheCall) {
  expectEdges("        if (a) goto L1;\n        work(1);\n    L1:\n"
              "        return;\n",
              "        if (a) goto L1;\n        work(1);\n    L1:\n"
              "        EDGE;\n        return;\n");
}

// --- Scopes in each other ---

TEST(SEHHolds, AnInnerTryLeavesBothByOneJump) {
  const std::string Inner = "        __try {\n"
                            "            __neverd_seh_hold();\n"
                            "            goto L1;\n"
                            "        } __except (1) {\n"
                            "        }\n"
                            "        g = *p;\n"
                            "    L1:\n"
                            "        g = 2;\n";
  // The label is in the outer `__try` and out of the inner one.
  std::string With = Inner;
  With.insert(With.find("            goto"), "            EDGE;\n");
  expectEdges(Inner, With);
}

TEST(SEHHolds, WhatAFinallyRunsIsAFunctionOfItsOwn) {
  expectNoEdge("        __try {\n            g = *p;\n"
               "        } __finally {\n            while (a) {\n"
               "                a = *p;\n            }\n"
               "            if (a) return;\n"
               "            if (b) __builtin_trap();\n        }\n");
  expectEdges("        __try {\n            return;\n"
              "        } __finally {\n        }\n",
              "        __try {\n            EDGE;\n            return;\n"
              "        } __finally {\n        }\n");
}

TEST(SEHHolds, AHandlerInTheTryLeavesItToo) {
  expectEdges("        __try {\n            g = *p;\n"
              "        } __except (1) {\n            return;\n        }\n",
              "        __try {\n            g = *p;\n"
              "        } __except (1) {\n            EDGE;\n"
              "            return;\n        }\n");
}

TEST(SEHHolds, OnlyAHeldTryNeedsEdges) {
  const std::string Plain = "    __try {\n        g = *p;\n        return;\n"
                            "    } __except (1) {\n    }\n"
                            "    while (a) {\n        a = *p;\n    }\n";
  EXPECT_EQ(withEdges(Plain), Plain);
  EXPECT_EQ(withEdges(Plain + held("        g = *q;\n")),
            Plain + held("        g = *q;\n"));
}

// --- What cannot be told ---

TEST(SEHHolds, StatementsNobodyKnowsHaveNoPlaces) {
  // One name for two places.
  expectNoPlace("    L1:\n        g = 1;\n    L1:\n        goto L1;\n");
  expectNoPlace("        goto *targets[a];\n");
  expectNoPlace("        g = ({ if (a) return; 1; });\n");
  expectNoPlace("        g = ({ __try { g = *q; } __except (1) { } 1; });\n");
  expectNoPlace("        while (a) {\n            g = ({ if (b) break; 1; });\n"
                "        }\n");
  // Forms the writers do not print.
  expectNoPlace("        do g = *p; while (a);\n");
  expectNoPlace("        switch (a) {\n        case b ? 1 : 2:\n"
                "            g = 1;\n        }\n");
  expectNoPlace("        g = 1\n");
  expectNoPlace("        g = 1;\n        }\n");
  // A hold that begins no `__try`.
  EXPECT_EQ(withEdges("    __neverd_seh_hold();\n    g = *p;\n"), None);
  expectNoPlace("        g = 1;\n        __neverd_seh_hold();\n");
  for (const llvm::StringRef Body :
       {"    __neverd_seh_hold();\n    g = *p;\n", "    goto L1;\n",
        "    for (uint32_t i = 0; i < 3; ++i) g = *p;\n"})
    EXPECT_EQ(withEdges(Body, /*Numbered=*/true), None) << Body.str();
}

// --- What the compiler reads ---

TEST(SEHHolds, OnlyWhatClangReadsCounts) {
  const std::string Text =
      (Head + "#if defined(__clang__)\n#endif\n" + Tail).str();
  EXPECT_TRUE(PrintedDefinition::read(Text));
  // The other compiler's branch closes another brace.
  const std::string Branches = ("        g = *p;\n" + c_stub::ClangWinEH +
                                "        if (a) {\n            return;\n"
                                "#else\n"
                                "        if (b) {\n            return;\n"
                                "#endif\n"
                                "        }\n")
                                   .str();
  std::string With = Branches;
  With.insert(With.find("            return;"), "            EDGE;\n");
  expectEdges(Branches, With);
}

TEST(SEHHolds, ACommentIsNoCode) {
  expectNoEdge("        /* return; while (1) { */\n        g = *p;\n"
               "        // goto L1;\n");
}

TEST(SEHHolds, AConditionLeftOpenIsNoDefinition) {
  EXPECT_FALSE(PrintedDefinition::read("void f(void) {\n#if A\n}\n"));
  EXPECT_FALSE(PrintedDefinition::read("void f(void) {\n#endif\n}\n"));
  EXPECT_FALSE(PrintedDefinition::read("void f(void) { \"open\n }\n"));
}

// --- The number of the `__try` on 32-bit x86 ---

/// Check that \p Body becomes \p With where Clang numbers the `__try`s.
void expectNumbered(llvm::StringRef Body, llvm::StringRef With) {
  EXPECT_EQ(withEdges(Body, /*Numbered=*/true), With.str()) << Body.str();
}
void expectNoneNumbered(llvm::StringRef Body) { expectNumbered(Body, Body); }

/// A `__try` around \p Body with an empty handler.
std::string tried(llvm::StringRef Body) {
  return ("    __try {\n" + Body + "    } __except (1) {\n    }\n").str();
}
constexpr llvm::StringLiteral Fault = "        g = *p;\n";
constexpr llvm::StringLiteral Quiet = "        g = 2;\n";

/// Check that \p Body in a `__try` becomes \p With.
void expectTried(llvm::StringRef Body, llvm::StringRef With) {
  expectNumbered(tried(Body), tried(With));
}

TEST(SEHNumbers, BehindATryTheCodeIsStillInIt) {
  const std::string Try = tried(Fault);
  expectNumbered(Try + "    g = *q;\n    g = *p;\n",
                 Try + "    EDGE;\n    g = *q;\n    g = *p;\n");
  // What cannot fault asks nothing.
  expectNumbered(Try + "    g = 1;\n    return *q;\n",
                 Try + "    g = 1;\n    EDGE;\n    return *q;\n");
  // The next `__try` writes its own.
  expectNoneNumbered(Try + Try + "    return g + 1;\n");
  // And so it is with one that is left by its name.
  const std::string Left = tried("        __leave;\n");
  expectNumbered(Left + "    g = *q;\n", Left + "    EDGE;\n    g = *q;\n");
}

/// A `__finally` that runs \p Work.
std::string cleaned(llvm::StringRef Work) {
  return ("    __try {\n        g = *p;\n    } __finally {\n" + Work +
          "    }\n")
      .str();
}
constexpr llvm::StringLiteral CalledEdge = "__neverd_seh_hold();";

TEST(SEHNumbers, AFinallyMayBeExpandedBehindItsTry) {
  // What it runs is then still in the `__try`, and so is what follows it.
  const std::string Hold = ("        " + CalledEdge + "\n").str();
  expectNumbered(cleaned("        g = *q;\n") + "    g = *q;\n",
                 cleaned(Hold + "        g = *q;\n") + "    g = *q;\n");
  expectNumbered(cleaned("        work(1);\n"),
                 cleaned(Hold + "        work(1);\n"));
  expectNumbered(cleaned("        g = 1;\n") + "    g = *q;\n",
                 cleaned("        g = 1;\n") + "    " + CalledEdge.str() +
                     "\n    g = *q;\n");
  // In another `__try` it is a call.
  expectNoneNumbered(tried(cleaned("        g = *q;\n") + Fault.str()));
  // What it leaves is then nothing to the code behind that.
  expectNoneNumbered(tried(cleaned("        while (a) g = 1;\n"
                                   "        g = *q + 1;\n") +
                           "        _mm_pause();\n"));
}

TEST(SEHNumbers, ATryThatNeverEndsLeavesNothingBehindIt) {
  // Only its handler goes on there, with the number of what is around it.
  expectNoneNumbered("    __try {\n        work(*p);\n        return;\n"
                     "    } __except (1) {\n        g = *q;\n    }\n"
                     "    g = *p;\n");
  expectNoneNumbered("    __try {\n        return;\n    } __finally {\n    }\n"
                     "    g = *q;\n");
  // Nor does a trap lead on to what stands behind it.
  expectNoneNumbered(tried("        if (a) {\n            __builtin_trap();\n"
                           "        }\n" +
                           Fault.str()));
}

TEST(SEHNumbers, AnEmptyTryThatHandlesNothingPutsItRight) {
  const std::string Reset = "    __try {\n    } __except (0) {\n    }\n";
  expectNoneNumbered(tried(Fault) + Reset + "    g = *q;\n");
  // Not where it is the handler's, nor where it is not empty.
  for (const std::string &Try :
       {tried(""),
        std::string("    __try {\n        g = 1;\n    } __except (0) {\n"
                    "    }\n")})
    expectNumbered(Try + "    g = *q;\n", Try + "    EDGE;\n    g = *q;\n");
  // The number of the next call may come too early behind it.
  const std::string Leaves = "    __try {\n    } __except (0) {\n"
                             "        return;\n    }\n    g = *q;\n";
  expectNumbered(Leaves + tried(Fault), Leaves + "    EDGE;\n" + tried(Fault));
}

TEST(SEHNumbers, OutsideACallMayBeExpanded) {
  const std::string Try = tried(Fault);
  expectNumbered(Try + "    work(1);\n    g = *q;\n",
                 Try + "    EDGE;\n    work(1);\n    g = *q;\n");
  expectNumbered(Try + "    g = ((int (*)(int))v1)(2);\n",
                 Try + "    EDGE;\n    g = ((int (*)(int))v1)(2);\n");
  for (const llvm::StringRef Raising :
       {"neverd_fill(3);", "g = __rdtsc();", "memcpy(p, q, 8);", "g = a / b;",
        "g = a % b;", "g /= b;", "g %= b;"})
    expectNumbered((Try + "    " + Raising + "\n").str(),
                   (Try + "    EDGE;\n    " + Raising + "\n").str());
  for (const llvm::StringRef Calm :
       {"g = __builtin_bswap32(v1) + sizeof(v1);",
        "g = __builtin_clz(v1) + __builtin_ctz(v2);",
        "g = __builtin_popcount(v1) + __builtin_rotateleft32(v2, 3);",
        "if (a) __builtin_unreachable();", "v1 = (word_t (*)(int))v2;",
        "g = v1 * v2 + 3 * v1;"})
    expectNoneNumbered((Try + "    " + Calm + "\n").str());
}

TEST(SEHNumbers, WhatTheDefinitionDeclaresIsThere) {
  // Nothing raises where it is read, by a cast of its address or not.
  const std::string Try = tried(Fault);
  const std::string Locals =
      "    _Alignas(16) uint8_t frame0[80];\n    uint32_t *v1;\n"
      "    struct {\n        uint32_t *next;\n        uint32_t bytes[4];\n"
      "    } stack_storage;\n";
  for (const llvm::StringRef Own :
       {"*(uint32_t *)((char *)&frame0 + 31)",
        "*(uint32_t *)(uintptr_t)((char *)&frame0 + 31 - 4)",
        "*((uint32_t volatile *)(&v1))", "*(uint8_t *)&v1",
        "*(uint32_t *)&stack_storage.next",
        "*(uint64_t *)((char *)&stack_storage.bytes + 4)",
        "((volatile struct word { uint32_t value; } *)(&frame0))->value"}) {
    expectNoneNumbered(Locals + Try + "    g = " + Own.str() + ";\n");
    expectNoneNumbered(Locals + Try + "    " + Own.str() + " = 1;\n");
  }
  // What a pointer in it leads to may not be, nor what an index reaches, nor
  // an object of the program.
  for (const llvm::StringRef Other :
       {"*(uint32_t *)((char *)&frame0 + v2)", "*(uint32_t *)v1", "*v1",
        "*stack_storage.next", "*(uint32_t *)(&stack_storage.next[v2])",
        "*(uint32_t *)((char *)&global + 4)", "*(&frame0 + 31)[v2]",
        "((struct word { uint32_t value; } *)(v1))->value",
        "*(uint32_t *)(&v1->next)", "*(uint32_t *)((char *)&frame0 * 2)",
        "*(uint32_t *)((v2 * v3) & v1)", "*(uint32_t *)((v2) & v1)"}) {
    const std::string Read = "    g = " + Other.str() + ";\n";
    expectNumbered(Locals + Try + Read, Locals + Try + "    EDGE;\n" + Read);
  }
  // The name of a value is no declaration.
  const std::string Global = "    g = *(uint32_t *)&global;\n";
  for (const llvm::StringRef Names :
       {"    return global;\n", "    if (*global) return;\n"})
    expectNumbered(Try + Global + Names.str(),
                   Try + "    EDGE;\n" + Global + Names.str());
}

TEST(SEHNumbers, NorDoesAnAccessToTheStorageThatIsAlignedByHand) {
  const std::string Try = tried(Fault);
  const std::string Storage =
      c_stub::win32AlignedRecord("struct frame_1000", "stack_storage");
  for (const llvm::StringRef Own :
       {"stack_storage->var_m8", "stack_storage->pair.low",
        "*(uint64_t *)&stack_storage->var_m8", "*(uint8_t *)stack_storage",
        "*(uint32_t *)((uint8_t *)stack_storage + 12)",
        "*(uint32_t *)((char *)&(*stack_storage) + 12)",
        "(*stack_storage).var_m8"}) {
    const std::string Read = "    g = " + Own.str() + ";\n";
    expectNoneNumbered(Storage + Try + Read);
    // Nor does it where a `return` computes it, so that an edge before it is
    // enough.
    const std::string Return = "        return " + Own.str() + ";\n";
    expectNumbered(Storage + held(Return),
                   Storage + held("        EDGE;\n" + Return));
  }
  for (const llvm::StringRef Other :
       {"*stack_storage->next", "stack_storage->next->x",
        "*(uint32_t *)((uint8_t *)stack_storage + v1)",
        "*(uint32_t *)&stack_storage->next->x"}) {
    const std::string Read = "    g = " + Other.str() + ";\n";
    expectNumbered(Storage + Try + Read, Storage + Try + "    EDGE;\n" + Read);
    EXPECT_EQ(withEdges(Storage + held("        return " + Other.str() + ";\n"),
                        /*Numbered=*/true),
              None);
  }
  expectNumbered(Storage + Try + "    g = q->var_m8;\n",
                 Storage + Try + "    EDGE;\n    g = q->var_m8;\n");
  // So it is where the frame has no members.
  const std::string Bytes = c_stub::win32AlignedBytes(80, "frame0");
  expectNoneNumbered(Bytes + Try +
                     "    g = *(uint32_t *)((char *)&(*frame0) + 31);\n");
  expectNumbered(Bytes + Try + "    g = *(uint32_t *)((char *)&(*v1) + 31);\n",
                 Bytes + Try +
                     "    EDGE;\n"
                     "    g = *(uint32_t *)((char *)&(*v1) + 31);\n");
  // Another pointer may be anything.
  const std::string Other =
      "    struct frame_1000 *const stack_storage = (struct frame_1000 *)v1;\n";
  expectNumbered(Other + Try + "    g = stack_storage->var_m8;\n",
                 Other + Try + "    EDGE;\n    g = stack_storage->var_m8;\n");
}

TEST(SEHNumbers, ACalledFunctionMayTouchNoMemory) {
  // Then Clang writes nothing for it, and a division in it is unguarded where
  // `_mm_pause` took the number away.
  for (const llvm::StringRef Call :
       {"work(1);", "work(*p);", "a && work(1);", "g = (a ? work(1) : 2) + 1;",
        "((int (*)(int))v1)(2);"})
    expectTried(
        ("        _mm_pause();\n        " + Call + "\n" + Fault).str(),
        ("        _mm_pause();\n        EDGE;\n        " + Call + "\n" + Fault)
            .str());
  // The C library's is one it knows nothing about, unless it is passed over.
  expectTried(
      ("        _mm_pause();\n        memset(a, 0, 8);\n" + Fault).str(),
      ("        _mm_pause();\n        __neverd_seh_memset(a, 0, 8);\n" + Fault)
          .str());
  for (const llvm::StringRef Chosen : {"a && ", "a || ", "b ? 0 : "})
    expectTried(("        _mm_pause();\n        " + Chosen +
                 "memset(a, 0, 8);\n" + Fault)
                    .str(),
                ("        _mm_pause();\n        " + Chosen +
                 "__neverd_seh_memset(a, 0, 8);\n        EDGE;\n" + Fault)
                    .str());
  // A type is no call, nor is a cast.
  for (const llvm::StringRef Cast :
       {"g = (int (*)(int))v1;", "g = (word_t (*)(int))v1;",
        "g = (uint32_t)(v1 + 1);", "v2 = (struct pair *)(v1 + 1);"})
    expectTried(
        ("        _mm_pause();\n        " + Cast + "\n" + Fault).str(),
        ("        _mm_pause();\n        " + Cast + "\n        EDGE;\n" + Fault)
            .str());
}

TEST(SEHNumbers, TheNumberOfTheNextCallMayComeTooEarly) {
  // Clang does not know what a loop without a call leaves, nor what a handler
  // or a jump does. It then writes the number of the next call where the ways
  // to its block begin, before what may raise in that block.
  const std::string Loop = "    while (a) g = 1;\n";
  const std::string Read = "    g = *q;\n", Edge = "    EDGE;\n";
  const std::string Try = tried(Fault);
  expectNumbered(Loop + Read + Try, Loop + Read + Edge + Try);
  expectNumbered(Loop + "    if (*q) " + llvm::StringRef(Try).ltrim().str(),
                 Loop + "    if (*q) { EDGE; " +
                     llvm::StringRef(Try).ltrim().rtrim().str() + " }\n");
  expectNumbered("    L1:\n" + Read + Try + "    goto L1;\n",
                 "    L1:\n    EDGE;\n" + Read + Try + "    goto L1;\n");
  expectNumbered("    if (a) goto L1;\n    L1:\n" + Read + Try,
                 "    if (a) goto L1;\n    L1:\n" + Read + Edge + Try);
  const std::string Handler = "    __try {\n        return;\n"
                              "    } __except (1) {\n    }\n";
  expectNumbered(Handler + Read + Try, Handler + Read + Edge + Try);
  // It is known at the start, and nothing here may raise.
  expectNoneNumbered(Read + Try);
  expectNoneNumbered(Loop + "    g = 1;\n" + Try);
  // `do ... while (0)` is no loop.
  expectNoneNumbered("    do {\n        g = 1;\n    } while (0);\n" + Read +
                     Try);
}

TEST(SEHNumbers, NorMayTheOneOfWhatTakesItAway) {
  // A sum is no record, so reading it takes nothing away.
  const std::string Read = "        g = *p + 1;\n";
  const std::string Loop = "        while (a) g = 1;\n";
  expectTried(Loop + Read + "        _mm_pause();\n",
              Loop + Read + "        EDGE;\n        _mm_pause();\n");
  expectTried(Loop + "        g = __rdtsc() + *p;\n",
              Loop + "        EDGE;\n        g = __rdtsc() + *p;\n");
  // A call may raise, and may touch no memory.
  expectTried(Loop + "        work(1);\n        _mm_pause();\n",
              Loop + "        work(1);\n        EDGE;\n        _mm_pause();\n");
  expectTried(Loop + "        g = *p + 1;\n        uint32_t t1 = 1;\n",
              Loop + "        g = *p + 1;\n        EDGE;\n"
                     "        uint32_t t1 = 1;\n");
  expectTried("        {\n            uint32_t t1 = 1;\n    " + Loop + "    " +
                  Read + "        }\n",
              "        {\n            uint32_t t1 = 1;\n    " + Loop +
                  "            EDGE;\n    " + Read + "        }\n");
  // Behind an edge the number is known, also in each round of a loop.
  expectNumbered(
      held("        while (a) {\n            g = *p + 1;\n        }\n"
           "        _mm_pause();\n"),
      held("        while (a) {\n            EDGE;\n"
           "            g = *p + 1;\n        }\n"
           "        _mm_pause();\n"));
}

TEST(SEHNumbers, NorMayTheOneBehindAWayOut) {
  // What a `__finally` runs is called on such a way.
  const auto Leaving = [](llvm::StringRef Way, bool InALoop = false) {
    const std::string Try =
        "    __try {\n        while (a) g = 1;\n        g = *p + 1;\n" +
        Way.str() + "    } __finally {\n    }\n";
    return InALoop ? "    while (b) {\n" + Try + "    }\n    L1:\n"
                   : Try + "    L1:\n";
  };
  const std::string Hold = ("        " + CalledEdge + "\n").str();
  for (const llvm::StringRef Way : {"        return;\n", "        goto L1;\n"})
    expectNumbered(Leaving(Way), Leaving(Hold + Way.str()));
  for (const llvm::StringRef Way : {"        break;\n", "        continue;\n"})
    expectNumbered(Leaving(Way, true), Leaving(Hold + Way.str(), true));
  // The end of the `__try` has its own number, and so has a `__leave`.
  expectNoneNumbered(Leaving(""));
  expectNoneNumbered(Leaving("        __leave;\n"));
  // The value may raise too.
  const std::string Returns = "    __try {\n        while (a) g = 1;\n"
                              "        return *p;\n    } __finally {\n    }\n";
  std::string With = Returns;
  With.insert(With.find("        return"), Hold);
  expectNumbered(Returns, With);
}

TEST(SEHNumbers, WhatIsNoCallToClangTakesItAway) {
  for (const llvm::StringRef Taking :
       {"_mm_pause();", "g = __rdtsc();", "neverd_fill(3);", "__asm { cpuid }",
        "__asm__ volatile(\"mov %fs:0, %eax\");", "pair = other;",
        "pairs.one = *(struct pair *)p;",
        "g = ({ uint32_t t1 = 1; t1 + 1; });"}) {
    const std::string Before = ("        " + Taking + "\n").str();
    expectTried(Before + Fault.str(), Before + "        EDGE;\n" + Fault.str());
    expectTried(Before + Quiet.str(), Before + Quiet.str());
  }
  // Outside of every `__try` what it writes is right.
  expectNoneNumbered("    _mm_pause();\n    g = *p;\n");
}

TEST(SEHNumbers, NumbersAndPointersAreNoRecords) {
  // Two types may have members of one name.
  const std::string Declared =
      "    uint32_t v1;\n    struct pair *v2;\n    struct pair v3;\n"
      "    enum kind v4;\n    const v5;\n    uint32_t pair v6;\n"
      "    struct {\n        struct pair both;\n    } v7;\n"
      "    struct {\n        uint32_t both;\n    } v8;\n";
  const auto InTry = [&](llvm::StringRef Copy, bool Takes) {
    const std::string Before = ("        " + Copy + "\n").str();
    expectNumbered(Declared + tried(Before + Fault.str()),
                   Declared + tried(Before + (Takes ? "        EDGE;\n" : "") +
                                    Fault.str()));
  };
  for (const llvm::StringRef Number : {"v1 = v3.one;",
                                       "v2 = other.two;",
                                       "x.one = v1;",
                                       "x.one = v2;",
                                       "x.one = v4;",
                                       "*(uint32_t *)x.one = x.two;",
                                       "x.one = (uint32_t)x.two;",
                                       "x.one = x.two + 1;",
                                       "x.one = &v3;",
                                       "x.one = 3;",
                                       "x.one = (v1);",
                                       "x.one = a ? b : v1;",
                                       "x.one = L\"two\";",
                                       "x.one = v9 * v8;",
                                       "x.one = x.two * 3;",
                                       "x.one = (kind)v1;",
                                       "x.one = (uint32_t)*v2;",
                                       "x.one = 1, a, b;",
                                       "x.one = a ? b : *(uint32_t *)v2;",
                                       "v1 = (*(uint32_t *)x.one = x.two);",
                                       "v1 = (*(uint32_t *)x.one = x.two, 3);"})
    InTry(Number, false);
  for (const llvm::StringRef Record :
       {"v3 = x.one;", "x.one = x.two;", "x.one = v3;", "x.one = a ? b : v3;",
        "x.one = v5;", "x.one = v6;", "v7.both = x.two;",
        "x.one = x.two = x.three;", "x.one = (a, x.two);", "x.one = *v2;",
        "x.one = a ? b : *v2;", "x.one = (a, *v2);",
        "x.one = a == 2 ? y.two : x.two;", "v1 = (x.one = x.two).three;",
        "x.one = x.two, g = 1;", "g = 1, x.one = x.two;",
        "x.one = a ? b : *(struct pair *)v2;"})
    InTry(Record, true);
}

TEST(SEHNumbers, AnAssemblyThatMayUnwindIsACall) {
  const auto InTry = [](llvm::StringRef Assembly, llvm::StringRef With) {
    expectTried(("        " + Assembly + "\n" + Fault).str(),
                ("        " + With + "\n" + Fault).str());
  };
  InTry("__asm__ volatile(\"int3\");",
        "__asm__ volatile(\"int3\" : : : \"unwind\");");
  InTry("__asm__ volatile(\"in %1, %0\" : \"=a\"(v1));",
        "__asm__ volatile(\"in %1, %0\" : \"=a\"(v1) : : \"unwind\");");
  InTry("__asm__ volatile(\"out %0, %1\" : : \"a\"(v1), \"Nd\"(9));",
        "__asm__ volatile(\"out %0, %1\" : : \"a\"(v1), \"Nd\"(9) : "
        "\"unwind\");");
  InTry("__asm__ volatile(\"hlt\" ::: \"memory\");",
        "__asm__ volatile(\"hlt\" ::: \"memory\", \"unwind\");");
  InTry("__asm__ volatile(\"hlt\" ::: );",
        "__asm__ volatile(\"hlt\" :::  \"unwind\");");
  InTry("__asm__ volatile(\"hlt\" ::: \"unwind\");",
        "__asm__ volatile(\"hlt\" ::: \"unwind\");");
  // What it reads is read before it.
  expectTried("        _mm_pause();\n"
              "        __asm__ volatile(\"nop\" : : \"r\"(*p));\n",
              "        _mm_pause();\n        EDGE;\n        __asm__ "
              "volatile(\"nop\" : : \"r\"(*p) : \"unwind\");\n");
  // Outside it stays what it is.
  expectNoneNumbered("    __asm__ volatile(\"int3\");\n");
}

TEST(SEHNumbers, AnIntrinsicThatMayRaiseBecomesACall) {
  for (const auto &[Name, Call] :
       {std::pair("memcpy(p, q, 8);", "__neverd_seh_memcpy(p, q, 8);"),
        std::pair("memmove(p, q, 8);", "__neverd_seh_memmove(p, q, 8);"),
        std::pair("memset(p, 0, 8);", "__neverd_seh_memset(p, 0, 8);"),
        std::pair("__builtin_memcpy(p, q, 8);",
                  "__neverd_seh__builtin_memcpy(p, q, 8);"),
        std::pair("__debugbreak();", "__neverd_seh__debugbreak();"),
        std::pair("__int2c();", "__neverd_seh__int2c();"),
        std::pair("__builtin_ia32_fwait();",
                  "__neverd_seh__builtin_ia32_fwait();")}) {
    expectTried(("        " + llvm::Twine(Name) + "\n" + Fault).str(),
                ("        " + llvm::Twine(Call) + "\n" + Fault).str());
    const std::string Outside = ("    " + llvm::Twine(Name) + "\n").str();
    expectNoneNumbered(Outside);
  }
}

TEST(SEHNumbers, OnlyWhatAUnitCallsIsDeclared) {
  // memcpy is the first of them, __debugbreak is one of the compiler's.
  const std::string Copies = c_stub::x86UnwindingCalls(1);
  EXPECT_TRUE(llvm::StringRef(Copies).contains(
      "\nextern void *__cdecl __neverd_seh_memcpy(void *, const void *, "
      "__SIZE_TYPE__) __asm__(\"_memcpy\");\n#else\n"
      "#define __neverd_seh_memcpy memcpy\n#endif\n"))
      << Copies;
  const auto CallsIn = [](llvm::StringRef Body) {
    std::string Text = (Head + tried(Body) + Tail).str();
    c_stub::HeldDefinition Held;
    Held.Care = c_stub::FaultCare::None;
    Held.Numbered = true;
    return c_stub::finishHeldDefinition(
               Text, Held, [](llvm::ArrayRef<csyntax::Token>) { return false; })
        .Names.Calls;
  };
  EXPECT_EQ(CallsIn("        work(1);\n"), 0u);
  EXPECT_EQ(CallsIn("        memcpy(p, q, 8);\n"), 1u);
  const std::string Break =
      c_stub::x86UnwindingCalls(CallsIn("        __debugbreak();\n"));
  EXPECT_TRUE(llvm::StringRef(Break).contains(
      "\n__attribute__((naked)) __neverd_seh_keeps static void "
      "__neverd_seh__debugbreak(void) { __asm__(\"int3\\n\\tret\"); }\n"))
      << Break;
  // What was declared is not declared again.
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  c_stub::SEHHoldNames Declared;
  c_stub::declareSEHHoldNames(OS, {true, 1}, Declared);
  const std::string Once = Text;
  c_stub::declareSEHHoldNames(OS, {true, 1}, Declared);
  c_stub::declareSEHHoldNames(OS, {}, Declared);
  EXPECT_EQ(Text, Once);
  EXPECT_EQ(Text, (c_stub::SEHHoldSupport + Copies).str());
  c_stub::declareSEHHoldNames(OS, {true, 3}, Declared);
  EXPECT_EQ(Text, Once + c_stub::x86UnwindingCalls(2));
}

TEST(SEHNumbers, AnInstructionInMicrosoftsFormHasOneThatMayUnwind) {
  const auto Both = [](llvm::StringRef Block, llvm::StringRef Instruction) {
    return ("\n" + c_stub::ClangWinEH + "        __asm__ volatile(\"" +
            Instruction + "\" ::: \"unwind\");\n#else\n        " + Block +
            "\n#endif\n")
        .str();
  };
  for (const auto &[Block, Instruction] :
       {std::pair("__asm { hlt }", "hlt"),
        std::pair("__asm { fwait };", "fwait"),
        std::pair("__asm {\n            int 2Dh\n        }", "int $45"),
        std::pair("__asm { int 3 }", "int $3"),
        std::pair("__asm { _emit 0xf1 }", ".byte 0xf1")}) {
    const std::string Before = "        " + std::string(Block) + "\n";
    expectTried(Before + Fault.str(),
                "        " + Both(Block, Instruction) + "\n" + Fault.str());
    expectNoneNumbered(Before);
  }
  expectTried("        if (a) __asm { hlt }\n        else g = 1;\n",
              "        if (a) " + Both("__asm { hlt }", "hlt") +
                  "\n        else g = 1;\n");
  // Others take or leave something, or raise nothing.
  for (const llvm::StringRef Block :
       {"__asm { cpuid }", "__asm { mov eax, _eax\n int 2Dh }", "__asm { }",
        "__asm { int 3\n hlt }", "__asm { fnclex }", "__asm { _emit 0x90 }",
        "__asm { int 2Dx }"})
    expectTried(("        " + Block + "\n" + Fault).str(),
                ("        " + Block + "\n        EDGE;\n" + Fault).str());
}

TEST(SEHNumbers, ARoutineOfTheProgramStaysACall) {
  llvm::StringSet<> Routines;
  Routines.insert("_initterm");
  Routines.insert("_rotl");
  const auto InTry = [&](llvm::StringRef Call, bool Known) {
    const std::string Body = tried(("        " + Call + "\n" + Fault).str());
    return withEdges(Body, /*Numbered=*/true, Known ? &Routines : nullptr);
  };
  // A name of the compiler's may stand for anything.
  EXPECT_EQ(InTry("_initterm(a, b);", false),
            tried("        _initterm(a, b);\n        EDGE;\n" + Fault.str()));
  EXPECT_EQ(InTry("_initterm(a, b);", true),
            tried("        _initterm(a, b);\n" + Fault.str()));
  // One of the writers' own is called with the right number.
  for (const llvm::StringRef Own :
       {"g = __neverd_seh_load32(p) + 1;", "__neverd_seh_save(state, 0);"}) {
    const std::string Body =
        "        _mm_pause();\n        " + Own.str() + "\n" + Fault.str();
    expectTried(Body, Body);
  }
  // It expands some of Microsoft's library.
  EXPECT_EQ(InTry("_rotl(a, 3);", true),
            tried("        _rotl(a, 3);\n        EDGE;\n" + Fault.str()));
  // A jump behind a call that is kept needs no edge.
  const std::string Leaves =
      held("        g = *p;\n        _initterm(a, b);\n        return;\n");
  EXPECT_EQ(withEdges(Leaves, false, &Routines), Leaves);
  EXPECT_NE(withEdges(Leaves), Leaves);
}

TEST(SEHNumbers, ATypesMembersAreNoVariables) {
  const std::string Declared = "    uint32_t v1;\n";
  for (const llvm::StringRef Access :
       {"v1 = ((const volatile struct __attribute__((packed, may_alias)) { "
        "uint32_t value; } *)((p + 4)))->value;",
        "((volatile struct __attribute__((packed)) { uint32_t value; } *)(p + "
        "4))->value = bits;",
        "((union two { uint32_t value; float other; } *)p)->value = bits;"})
    expectNoneNumbered(Declared +
                       tried(("        " + Access + "\n" + Fault).str()));
  // Another type's member may be a record.
  expectNumbered(
      Declared + tried("        ((struct { struct pair value; } *)p)->value = "
                       "bits;\n" +
                       Fault.str()),
      Declared + tried("        ((struct { struct pair value; } *)p)->value = "
                       "bits;\n        EDGE;\n" +
                       Fault.str()));
}

TEST(SEHNumbers, ATestIsNoPlaceForAStatement) {
  const std::string Try = tried(Fault);
  expectNumbered(Try + "    if (*p) g = 1;\n",
                 Try + "    EDGE;\n    if (*p) g = 1;\n");
  expectNumbered(Try + "    if (a) g = *p;\n",
                 Try + "    if (a) { EDGE; g = *p; }\n");
  expectNumbered(Try + "    if (a) g = 1; else if (*p) g = *q;\n",
                 Try + "    if (a) g = 1; else if ((EDGE, *p)) g = *q;\n");
  expectNumbered(Try + "    if (a) return *p;\n    g = *q;\n",
                 Try + "    if (a) { EDGE; return *p; }\n    EDGE;\n"
                       "    g = *q;\n");
  expectNumbered(Try + "    switch (*p) {\n    case 1:\n        g = *q;\n"
                       "    }\n",
                 Try + "    EDGE;\n    switch (*p) {\n    case 1:\n"
                       "        g = *q;\n    }\n");
}

TEST(SEHNumbers, WaysThatMeetAreAsSureAsTheLeastSure) {
  const std::string Try = tried(Fault);
  expectNumbered("    if (a) {\n" + Try + "    }\n    g = *q;\n",
                 "    if (a) {\n" + Try + "    }\n    EDGE;\n    g = *q;\n");
  expectNumbered("    if (a) {\n        g = 1;\n    } else {\n" + Try +
                     "    }\n    g = *q;\n",
                 "    if (a) {\n        g = 1;\n    } else {\n" + Try +
                     "    }\n    EDGE;\n    g = *q;\n");
  // The one that comes from it never arrives.
  expectNoneNumbered("    if (a) {\n" + Try +
                     "        return;\n    }\n"
                     "    g = *q;\n");
  const std::string Case = "    switch (a) {\n    case 1:\n        break;\n"
                           "    case 2:\n" +
                           Try;
  expectNumbered(Case + "    }\n    g = *q;\n",
                 Case + "    }\n    EDGE;\n    g = *q;\n");
  // One label is come to from the case before it.
  expectNumbered(Case + "    case 3:\n        g = *q;\n    }\n",
                 Case + "    case 3:\n        EDGE;\n        g = *q;\n"
                        "    }\n");
  expectNoneNumbered(Case + "        break;\n    case 3:\n"
                            "        g = *q;\n        break;\n    }\n");
  for (const llvm::StringRef First : {"", "    case 1:\n        break;\n"}) {
    const std::string Switch = Try + "    switch (a) {\n" + First.str();
    expectNumbered(Switch + "    default:\n        g = *q;\n    }\n",
                   Switch + "    default:\n        EDGE;\n        g = *q;\n"
                            "    }\n");
  }
  // Behind a `switch` come the choice of no label, and each `break`.
  for (const std::string &Choice :
       {Try + "    switch (a) {\n    case 1:\n        return;\n    }\n",
        "    switch (a) {\n    case 1:\n" + Try +
            "        break;\n    case 2:\n        return;\n    }\n"})
    expectNumbered(Choice + "    g = *q;\n",
                   Choice + "    EDGE;\n    g = *q;\n");
}

TEST(SEHNumbers, AJumpOutOfATryTakesItAlong) {
  const std::string Behind = "    return;\n    L1:\n    g = 1;\n    g = *q;\n";
  const std::string With =
      "    return;\n    L1:\n    g = 1;\n    EDGE;\n    g = *q;\n";
  const std::string Out = tried("        if (a) goto L1;\n");
  expectNumbered(Out + Behind, Out + With);
  // One in the code around it does not.
  expectNoneNumbered("    if (a) goto L1;\n" + Behind);
  // Unless that is behind a `__try`.
  const std::string Late = tried(Fault) + "    goto L1;\n";
  expectNumbered(Late + Behind, Late + With);
  // An inner one leaves only itself.
  expectTried("        __try {\n            goto L1;\n"
              "        } __except (1) {\n        }\n    L1:\n        g = *p;\n",
              "        __try {\n            goto L1;\n"
              "        } __except (1) {\n        }\n    L1:\n        EDGE;\n"
              "        g = *p;\n");
  // And so does a `break`.
  const std::string Breaks =
      "        while (1) {\n        __try {\n            break;\n"
      "        } __except (1) {\n            return;\n        }\n        }\n";
  expectTried(Breaks + Fault.str(), Breaks + "        EDGE;\n" + Fault.str());
  // Nothing comes to a label that nobody goes to behind a `return`.
  expectNoneNumbered("    if (a) {\n        return;\n    L9:\n        g = 1;\n"
                     "    }\n    g = *q;\n" +
                     tried(Fault));
  // What stands behind the jump is not come to.
  expectNoneNumbered(tried(Fault) + "    goto L1;\n    g = *q;\n    L1:\n"
                                    "    g = 1;\n");
}

TEST(SEHNumbers, ALoopComesBackWithIt) {
  const auto Loop = [](llvm::StringRef First) {
    return ("    while (a) {\n" + First + tried(Fault) + "    }\n").str();
  };
  expectNumbered(Loop("        g = *q;\n"),
                 Loop("        EDGE;\n        g = *q;\n"));
  expectNoneNumbered(Loop("        g = 1;\n"));
  expectNumbered("    while (*q) {\n" + tried(Fault) + "    }\n",
                 "    while ((EDGE, *q)) {\n" + tried(Fault) + "    }\n");
  expectNumbered("    do {\n" + tried(Fault) + "    } while (*q);\n",
                 "    do {\n" + tried(Fault) + "    } while ((EDGE, *q));\n");
  expectNumbered("    for (g = *p; a; g = *q) {\n" + tried(Fault) + "    }\n",
                 "    for (g = *p; a; (EDGE, g = *q)) {\n" + tried(Fault) +
                     "    }\n");
  // A `continue` comes back too, a `break` goes on behind the loop.
  expectNumbered("    while (a) {\n        g = *q;\n" +
                     tried("            continue;\n") +
                     "        return;\n"
                     "    }\n",
                 "    while (a) {\n        EDGE;\n        g = *q;\n" +
                     tried("            continue;\n") +
                     "        return;\n"
                     "    }\n");
  expectNumbered("    while (1) {\n        g = *q;\n" +
                     tried("            break;\n") +
                     "        g = *q;\n"
                     "    }\n    g = *p;\n",
                 "    while (1) {\n        g = *q;\n    EDGE;\n" +
                     tried("            break;\n") +
                     "        g = *q;\n"
                     "    }\n    EDGE;\n"
                     "    g = *p;\n");
  // A jump into the loop comes to its head from below only.
  expectNumbered("    goto L1;\n    while (*q) {\n    L1:\n" + tried(Fault) +
                     "    }\n",
                 "    goto L1;\n    while ((EDGE, *q)) {\n    L1:\n" +
                     tried(Fault) + "    }\n");
  // Nothing else leaves one that tests nothing.
  expectNumbered("    while (1) {\n        g = *q;\n        if (a) break;\n" +
                     tried(Fault) + "    }\n    g = *p;\n",
                 "    while (1) {\n        EDGE;\n        g = *q;\n"
                 "        if (a) break;\n" +
                     tried(Fault) + "    }\n    g = *p;\n");
  // `do ... while (0)` is left by its test and by a `break`.
  for (const llvm::StringRef Way : {"", "        break;\n"}) {
    const std::string Once =
        "    do {\n" + tried(Fault) + Way.str() + "    } while (0);\n";
    expectNumbered(Once + "    g = *q;\n", Once + "    EDGE;\n    g = *q;\n");
  }
  // What a `for` begins with runs before it.
  const std::string For = "    for (g = *q; a; g = 1) g = 2;\n";
  expectNumbered(tried(Fault) + For, tried(Fault) + "    EDGE;\n" + For);
}

TEST(SEHNumbers, ALifeBeginsAndEndsWithACall) {
  expectTried("        uint32_t t1 = *p;\n        g = *q;\n",
              "        uint32_t t1 = (EDGE, *p);\n        g = *q;\n");
  expectTried("        uint32_t t1 = 1, t2 = *p;\n",
              "        uint32_t t1 = 1, t2 = (EDGE, *p);\n");
  expectTried("        struct pair t1;\n        g = *q;\n",
              "        struct pair t1;\n        EDGE;\n        g = *q;\n");
  expectTried("        {\n            uint32_t t1 = 1;\n"
              "            work(t1);\n        }\n        g = *q;\n",
              "        {\n            uint32_t t1 = 1;\n            EDGE;\n"
              "            work(t1);\n        }\n        EDGE;\n"
              "        g = *q;\n");
  // A block without one ends as it is. A jump declares nothing.
  expectNoneNumbered(tried("        {\n            work(1);\n        }\n"
                           "        g = *q;\n"));
  expectNoneNumbered(tried("        if (a) goto L2;\n        goto L1;\n"
                           "    L2:\n        while (b) g = 1;\n"
                           "        __leave;\n"
                           "    L1:\n        g = 1;\n"));
  expectNoneNumbered(tried("        {\n            if (a) goto L2;\n"
                           "            goto L1;\n        L2:\n"
                           "            work(2);\n        }\n"
                           "        g = *q + 1;\n"
                           "    L1:\n        g = 1;\n"));
  for (const llvm::StringRef Life :
       {"word_t t1;", "word_t *t1 = v1;", "word_t (*t1)(int) = v1;",
        "const int t1 = 1;"}) {
    expectTried(("        " + Life + "\n" + Fault).str(),
                ("        " + Life + "\n        EDGE;\n" + Fault).str());
    // It ends with the block.
    const std::string Block = ("        {\n            " + Life + "\n").str();
    const llvm::StringRef Ends = "            work(1);\n        }\n";
    expectTried(Block + Ends.str() + "        g = *q;\n",
                Block + "            EDGE;\n" + Ends.str() +
                    "        EDGE;\n        g = *q;\n");
  }
  // The number of the call at its end may come too early.
  const auto Block = [](llvm::StringRef Edge, llvm::StringRef Way) {
    return ("        {\n            uint32_t t1 = 1;\n" + Edge +
            "            work(t1);\n            while (a) g = 1;\n"
            "            g = *p + 1;\n" +
            Edge + Way + "        }\n")
        .str();
  };
  for (const llvm::StringRef Way : {"", "            __leave;\n"})
    expectTried(Block("", Way), Block("            EDGE;\n", Way));
  // Outside of every `__try` that call has the right number.
  expectNoneNumbered("    uint32_t t1 = *p;\n    g = *q;\n" + tried(Fault));
  // No edge fits into a list of values.
  EXPECT_EQ(withEdges(tried("        uint32_t t1[2] = {*p, 1};\n"), true),
            None);
  expectNoneNumbered(tried("        uint32_t t1[2] = {2, 1};\n"));
}

TEST(SEHNumbers, AJumpOutOfABlockEndsTheLivesInIt) {
  // From a loop or a `switch` in it too.
  const std::string Lives = "        {\n            uint32_t t1 = 1;\n";
  const std::string Call = "            work(t1);\n";
  const std::string Edge = "            EDGE;\n";
  const std::string Behind = "        }\n        return;\n    L1:\n";
  for (const llvm::StringRef Way :
       {"            if (a) goto L1;\n",
        "            while (a) {\n                if (b) goto L1;\n"
        "            }\n",
        "            switch (a) {\n            case 1:\n"
        "                goto L1;\n            }\n"})
    expectTried(Lives + Call + Way.str() + Behind + Fault.str(),
                Lives + Edge + Call + Way.str() + Behind + "        EDGE;\n" +
                    Fault.str());
  // Those around an inner `__try` go on where that is left.
  const std::string Inner = "            __try {\n"
                            "                while (a) g = 1;\n"
                            "                g = *p + 1;\n"
                            "                __leave;\n"
                            "            } __except (1) {\n            }\n"
                            "        }\n";
  expectTried(Lives + Call + Inner, Lives + Edge + Call + Inner);
}

TEST(SEHNumbers, HoldsAndNumbersGoTogether) {
  expectNumbered(held("        _mm_pause();\n        g = *p;\n"
                      "        return;\n") +
                     "    g = *q;\n",
                 held("        _mm_pause();\n        EDGE;\n"
                      "        g = *p;\n        EDGE;\n        return;\n") +
                     "    g = *q;\n");
  // What the edge of a loop puts right stays so.
  expectNumbered(held("        while (a) {\n            g = *p + 1;\n"
                      "            _mm_pause();\n        }\n"),
                 held("        while (a) {\n            EDGE;\n"
                      "            g = *p + 1;\n            _mm_pause();\n"
                      "        }\n"));
  expectNumbered(held("        while (a) g = *p + 1;\n        _mm_pause();\n"),
                 held("        while (a) { EDGE; g = *p + 1; }\n"
                      "        _mm_pause();\n"));
  // Where it comes by once there is none.
  const std::string Pause = "        _mm_pause();\n";
  const std::string Once = "            g = *p + 1;\n        } while (0);\n";
  expectNumbered(held(Pause + "        do {\n" + Once),
                 held(Pause + "        do {\n            EDGE;\n" + Once));
  // One edge is enough for both.
  const std::string Jumps =
      "        if (a) goto L1;\n    L1:\n        g = *p + 1;\n";
  const std::string Behind = "    L2:\n    g = 1;\n";
  expectNumbered(held(Jumps + "        goto L2;\n") + Behind,
                 held(Jumps + "        EDGE;\n        goto L2;\n") + Behind);
  expectNumbered(
      held("        _mm_pause();\n        return (__builtin_trap(), 0);\n"),
      held("        _mm_pause();\n        EDGE;\n"
           "        return ((EDGE, __builtin_trap()), 0);\n"));
  // Behind a `break` too the next `__try` needs none of its own.
  const auto Loop = [&](llvm::StringRef Edge) {
    return "    while (1) {\n" +
           held((Jumps + Edge + "        break;\n").str()) + "    }\n" +
           tried(Quiet);
  };
  expectNumbered(Loop(""), Loop("        EDGE;\n"));
}

TEST(SEHNumbers, ACallIsTheEdgeWhereClangTakesNoAssembly) {
  // It may not compile one in a function with a `__finally`.
  const std::string Finally = "    __try {\n        g = 1;\n"
                              "    } __finally {\n        g = 2;\n    }\n";
  const std::string Try = tried(Fault);
  expectNumbered(Try + "    g = *q;\n" + Finally,
                 Try + "    __neverd_seh_hold();\n    g = *q;\n" + Finally);
  expectNumbered(Try + "    while (*q) g = 1;\n" + Finally,
                 Try + "    while ((__neverd_seh_hold(), *q)) g = 1;\n" +
                     Finally);
  // 64-bit code has neither the number nor the trouble.
  expectEdges("        g = *p;\n" + Finally + "        return;\n",
              "        g = *p;\n" + Finally +
                  "        EDGE;\n        return;\n");
}

TEST(SEHNumbers, ALongWayIsReadToItsEnd) {
  // Each reading learns of one more label.
  std::string Way = tried("        goto L0;\n") + "    return;\n";
  for (unsigned I = 0; I < 40; ++I)
    Way += "    L" + std::to_string(I) + ":\n    goto L" +
           std::to_string(I + 1) + ";\n";
  Way += "    L40:\n";
  expectNumbered(Way + "    g = *q;\n", Way + "    EDGE;\n    g = *q;\n");
}

// --- The words before the definition ---

/// What finishHeldDefinition makes of \p Body.
std::string finished(llvm::StringRef Body, c_stub::HeldDefinition Held,
                     bool General, bool NeedsSupport) {
  std::string Text = (Head + Body + Tail).str();
  const std::string Before = Text;
  const auto Finished = c_stub::finishHeldDefinition(
      Text, Held, [&](llvm::ArrayRef<csyntax::Token>) { return General; });
  EXPECT_EQ(Finished.Names.Holds, NeedsSupport) << Text;
  // They tell what went where.
  std::string Again = Before;
  for (const auto &Insertion : llvm::reverse(Finished.Insertions))
    Again.insert(Insertion.At, Insertion.Text);
  EXPECT_EQ(Again, Text);
  return Text;
}
std::string finished(llvm::StringRef Body, bool Complete, bool General) {
  return finished(Body, {0, c_stub::FaultCare::Held, Complete}, General,
                  /*NeedsSupport=*/true);
}

TEST(SEHHolds, ADefinitionSaysThatItHolds) {
  const std::string Body = held("        return;\n");
  EXPECT_TRUE(llvm::StringRef(finished(Body, true, false))
                  .starts_with("__neverd_seh_held\nvoid f(void) {\n"));
  EXPECT_TRUE(llvm::StringRef(finished(Body, true, true))
                  .starts_with("__neverd_seh_held __neverd_seh_general\n"
                               "void f(void) {\n"));
  EXPECT_TRUE(llvm::StringRef(finished(Body, true, true))
                  .contains("__neverd_seh_edge();\n        return;"));
}

TEST(SEHHolds, WithoutCertainPlacesTheDefinitionIsNotOptimized) {
  for (const std::string &C :
       {finished(held("        return *p;\n"), true, true),
        finished(held("        g = *p;\n"), false, true)}) {
    EXPECT_TRUE(llvm::StringRef(C).starts_with(c_stub::ClangWinEH)) << C;
    EXPECT_TRUE(llvm::StringRef(C).contains("__attribute__((optnone))")) << C;
    EXPECT_FALSE(llvm::StringRef(C).contains("__neverd_seh_edge")) << C;
    EXPECT_FALSE(llvm::StringRef(C).contains("__neverd_seh_held")) << C;
  }
}

TEST(SEHHolds, TheWordsStandBeforeTheDefinitionWithTheTry) {
  // A CRT's start-up code has an entry of its own that hands on a register.
  const std::string Entry =
      "#if !defined(__i386__)\n#error \"x86\"\n#endif\n"
      "__attribute__((naked)) int start(void) {\n    __asm__(\"jmp body\");\n"
      "}\nstatic int body(int a) __asm__(\"body\");\n";
  const std::string Body =
      "static int body(int a) {\n" + held("        return;\n") + "}\n";
  const auto Finished = [](std::string Text, size_t WordsAt, bool Numbered) {
    unsigned Asked = 0;
    c_stub::HeldDefinition Held;
    Held.WordsAt = WordsAt;
    Held.Numbered = Numbered;
    c_stub::finishHeldDefinition(Text, Held,
                                 [&](llvm::ArrayRef<csyntax::Token> Tokens) {
                                   ++Asked;
                                   return Tokens.front().Text == "static";
                                 });
    EXPECT_EQ(Asked, 1u);
    return Text;
  };
  std::string With = Body;
  With.insert(With.find("        return;"), "        __neverd_seh_edge();\n");
  const std::string Words = "__neverd_seh_held __neverd_seh_general\n";
  const std::string Before = "/* before */\nint g(void);\n";
  for (const bool Numbered : {false, true}) {
    EXPECT_EQ(Finished(Entry + Body, 0, Numbered), Entry + Words + With);
    EXPECT_EQ(Finished(Before + Body, Before.size(), Numbered),
              Before + Words + With);
    // Where nothing stands before it they stay where they are.
    EXPECT_EQ(Finished("/* its own */\n" + Body, 0, Numbered),
              Words + "/* its own */\n" + With);
    // Nor is another definition theirs.
    const std::string Other = "void h(void) {\n" + tried(Quiet) + "}\n";
    EXPECT_EQ(Finished(Other + Body, Other.size(), Numbered),
              Other + Words + With);
  }
}

TEST(SEHHolds, ADefinitionThatPrintsNoTryStaysAsItIs) {
  using c_stub::FaultCare;
  for (const FaultCare Care : {FaultCare::Held, FaultCare::InMemory}) {
    const std::string Body = "    g = *p;\n    typedef int word;\n";
    EXPECT_EQ(finished(Body, {0, Care, false, /*Numbered=*/true}, true, false),
              (Head + Body + Tail).str());
  }
}

TEST(SEHHolds, NumbersAskForNoWords) {
  using c_stub::FaultCare;
  const auto Numbered = [](llvm::StringRef Body, FaultCare Care, bool Complete,
                           bool NeedsSupport) {
    return finished(Body, {0, Care, Complete, /*Numbered=*/true},
                    /*General=*/false, NeedsSupport);
  };
  const std::string Behind = tried(Fault) + "    g = *q;\n";
  const std::string With = tried(Fault) + "    __neverd_seh_edge();\n"
                                          "    g = *q;\n";
  EXPECT_EQ(Numbered(tried("        work(1);\n"), FaultCare::None, true, false),
            (Head + tried("        work(1);\n") + Tail).str());
  EXPECT_EQ(Numbered(Behind, FaultCare::None, true, true),
            (Head + With + Tail).str());
  EXPECT_EQ(Numbered(Behind, FaultCare::NoInline, true, true),
            ("__declspec(noinline)\n" + Head + With + Tail).str());
  // They are right in one that is not optimized too.
  for (const std::string &C :
       {Numbered(Behind, FaultCare::InMemory, true, true),
        Numbered(Behind, FaultCare::Held, false, true)}) {
    EXPECT_TRUE(llvm::StringRef(C).contains("__attribute__((optnone))")) << C;
    EXPECT_TRUE(llvm::StringRef(C).ends_with((Head + With + Tail).str())) << C;
  }
}

// --- Definitions that compute with general registers alone ---

bool isGeneral(llvm::StringRef Body) {
  const std::string Text = (Head + Body + Tail).str();
  const auto Printed = PrintedDefinition::read(Text);
  if (!Printed) {
    ADD_FAILURE() << Text;
    return false;
  }
  return c_stub::fitsGeneralRegisters(
      Printed->tokens(), [](llvm::StringRef Name) { return Name == "_own"; });
}

TEST(SEHGeneralRegisters, IntegersAndPointersAre) {
  EXPECT_TRUE(isGeneral("    uint64_t v1 = *(uint64_t *)(a + 0x1E8);\n"
                        "    work(v1 / 3, \"3.5 mm\");\n"));
  EXPECT_TRUE(isGeneral("    _own(__readgsqword(0x188));\n"));
  EXPECT_TRUE(isGeneral("    v1 = neverd_llvm_umin_i64(v1, v2);\n"));
  EXPECT_TRUE(isGeneral("    v1 = NEVERD_WIN64_CALL_STACK_U64(0x1000, 8);\n"));
}

TEST(SEHGeneralRegisters, FloatingNumbersAndVectorsAreNot) {
  EXPECT_FALSE(isGeneral("    double v1;\n"));
  EXPECT_FALSE(isGeneral("    v1 = 2.5E+0;\n"));
  EXPECT_FALSE(isGeneral("    v1 = 2.5;\n"));
  EXPECT_FALSE(isGeneral("    v1 = 1e9;\n"));
  EXPECT_FALSE(isGeneral("    v1 = 0x1p4;\n"));
  EXPECT_FALSE(isGeneral("    __m128i v1;\n"));
  EXPECT_FALSE(isGeneral("    v1 = ((__v2di)v2)[1];\n"));
  EXPECT_FALSE(isGeneral(
      "    typedef uint32_t four __attribute__((vector_size(16)));\n"));
  EXPECT_TRUE(isGeneral("    v1 = 0x1E9;\n"));
  // The digit makes it one.
  EXPECT_TRUE(isGeneral("    v1 = __mapped;\n"));
}

TEST(SEHGeneralRegisters, NamesOfTheCompilerAreOnlyWhereTheyAreKnown) {
  EXPECT_FALSE(isGeneral("    v1 = __readmsr(0x10);\n"));
  EXPECT_FALSE(isGeneral("    _mm_storeu_si128(p, q);\n"));
  EXPECT_FALSE(isGeneral("    neverd_llvm_fabs_f64(v1);\n"));
  EXPECT_FALSE(isGeneral("    neverd_llvm_umin_v4i32(v1, v2);\n"));
  EXPECT_FALSE(isGeneral("    neverd_llvm_other_i64(v1);\n"));
  EXPECT_FALSE(isGeneral("    NEVERD_OTHER(v1);\n"));
  // Nothing is called here.
  EXPECT_TRUE(isGeneral("    v1 = &_other;\n"));
  EXPECT_FALSE(isGeneral("    _other();\n"));
}

TEST(SEHGeneralRegisters, AMacroPicksWhatItsCompilerKnows) {
  EXPECT_TRUE(isGeneral("    v1 = NEVERD_X86_RDMSR(_other(16), (v2));\n"));
  // Only between its parentheses.
  EXPECT_FALSE(isGeneral("    v1 = NEVERD_X86_RDMSR(16);\n"
                         "    _other(16);\n"));
}

TEST(SEHGeneralRegisters, NorMayItAskForOtherInstructions) {
  EXPECT_FALSE(isGeneral(
      "    __attribute__((target(\"avx2\"))) uint64_t other(uint64_t);\n"));
}

TEST(SEHGeneralRegisters, AssemblyNamesItsRegisters) {
  EXPECT_TRUE(isGeneral(
      "    __asm__ volatile(\"xchg %0, %1\" : \"+r\"(v1), \"+m\"(*p));\n"));
  EXPECT_FALSE(isGeneral("    __asm__(\"nop\" : \"=x\"(v1));\n"));
  EXPECT_FALSE(isGeneral("    __asm__(\"nop\" : \"=t\"(v1));\n"));
  EXPECT_FALSE(
      isGeneral("    __asm__ volatile(\"nop\" ::: \"xmm6\", \"memory\");\n"));
  EXPECT_FALSE(isGeneral("    __asm__ volatile(\"nop\" ::: \"st\");\n"));
  EXPECT_FALSE(isGeneral("    __asm__ volatile(\"nop\" ::: \"st(1)\");\n"));
  EXPECT_FALSE(isGeneral("    __asm__ volatile(\"fchs # %st\");\n"));
  // What follows is no part of it.
  EXPECT_TRUE(isGeneral("    __asm__ volatile(\"nop\");\n"
                        "    work(1, \"3.5 mm\");\n"));
}

TEST(SEHGeneralRegisters, ADivisionOfWideNumbersReturnsInAVectorRegister) {
  EXPECT_TRUE(isGeneral("    v1 = (uint64_t)((unsigned __int128)a * b);\n"));
  EXPECT_FALSE(isGeneral("    v1 = (uint64_t)((unsigned __int128)a / b);\n"));
  EXPECT_FALSE(isGeneral("    v1 = (uint64_t)((_BitInt(128))a % b);\n"));
  EXPECT_FALSE(isGeneral("    unsigned __int128 v9;\n"
                         "    v9 = a;\n"
                         "    v1 = (uint64_t)(v9 / b);\n"));
  // Other statements divide what fits a register.
  EXPECT_TRUE(isGeneral("    v1 = (uint64_t)((unsigned __int128)a * b);\n"
                        "    v1 = v1 / 3;\n"));
  EXPECT_TRUE(isGeneral("    v1 = (uint64_t)((_BitInt(56))a / 3);\n"));
  EXPECT_TRUE(isGeneral("    v1 = (uint64_t)((_BitInt(64))a / 3);\n"));
}

TEST(SEHGeneralRegisters, AWideNumberIsKnownByItsName) {
  const auto Uses = [](llvm::StringRef Declared, llvm::StringRef Then) {
    return isGeneral(("    " + Declared + "\n    " + Then + "\n").str());
  };
  for (llvm::StringRef Declared :
       {"unsigned __int128 v9 = a;", "unsigned _BitInt(128) v9 = a;"}) {
    EXPECT_FALSE(Uses(Declared, "v9 /= 3;"));
    EXPECT_FALSE(Uses(Declared, "v9 %= 3;"));
    // Another statement, also one in braces, may divide other numbers.
    EXPECT_TRUE(Uses(Declared, "v1 = b / 3;\n    v9 = v1;"));
    EXPECT_TRUE(Uses(Declared, "while (v9) { v1 = b / 3; }"));
    EXPECT_TRUE(
        Uses(Declared, "uint64_t v2[1] = { (uint64_t)v9 }, v3 = b / 3;"));
    EXPECT_TRUE(Uses(Declared, "v1 = b;\n    v2 = v1 / 3;"));
  }
  EXPECT_FALSE(Uses("unsigned __int128 *v9 = a;", "v1 = *v9 / 3;"));
  // A cast declares nothing.
  EXPECT_TRUE(
      Uses("v1 = (uint64_t)((unsigned __int128)a >> v2);", "v3 = v2 / 3;"));
}

} // namespace

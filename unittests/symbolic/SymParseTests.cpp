//===- SymParseTests.cpp - Surface syntax and the round trip --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Covers the infix syntax and, most importantly, the identity that lets the
/// rest of the engine treat text as a faithful representation of a node:
///
///     parseSymExpr(Ctx, Ctx.toString(R), Ctx.width(R)).Root == R
///
/// The randomised case at the end of this file is the real test of it.  A
/// printer that drops a pair of brackets or a parser that mis-associates one
/// operator would produce an expression that still looks plausible, so nothing
/// short of comparing interned nodes over a large sample catches it.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/symbolic/SymParse.h"

#include <random>

using namespace neverd::symbolic;

namespace {

constexpr uint32_t W32 = 32;

SymRef parse(SymContext &Ctx, llvm::StringRef Text, uint32_t Width = W32) {
  SymParseResult R = parseSymExpr(Ctx, Text, Width);
  if (!R.ok()) {
    ADD_FAILURE() << Text.str() << ": " << R.Error;
    // A failed parse leaves an invalid ref, which every accessor would index
    // out of bounds.  Hand back something inert so the assertion above is what
    // the reader sees rather than a crash further down.
    return Ctx.mkZero(Width);
  }
  return R.Root;
}

/// Assert that two spellings denote the same interned node.
void same(llvm::StringRef A, llvm::StringRef B, uint32_t Width = W32) {
  SymContext Ctx;
  EXPECT_EQ(parse(Ctx, A, Width), parse(Ctx, B, Width))
      << A.str() << "  vs  " << B.str();
}

std::string errorOf(llvm::StringRef Text, uint32_t Width = W32) {
  SymContext Ctx;
  SymParseResult R = parseSymExpr(Ctx, Text, Width);
  EXPECT_FALSE(R.ok()) << Text.str() << " unexpectedly parsed";
  return R.Error;
}

//===----------------------------------------------------------------------===//
// Precedence and associativity
//===----------------------------------------------------------------------===//

TEST(SymParse, PrecedenceFollowsC) {
  same("a | b & c", "a | (b & c)");
  same("a ^ b & c", "a ^ (b & c)");
  same("a | b ^ c", "a | (b ^ c)");
  same("a + b * c", "a + (b * c)");
  same("a * b + c", "(a * b) + c");
  same("a + b < c", "(a + b) < c");
  same("a < b == c < d", "(a < b) == (c < d)");
  same("a << b + c", "a << (b + c)");
  same("~a * b", "(~a) * b");
  same("-a + b", "(-a) + b");
  same("a && b || c", "(a && b) || c");
  same("a || b && c", "a || (b && c)");
}

TEST(SymParse, BinaryOperatorsAreLeftAssociativeAndTheTernaryIsRight) {
  same("a - b - c", "(a - b) - c");
  same("a / b / c", "(a / b) / c");
  same("a % b % c", "(a % b) % c");
  same("a << b << c", "(a << b) << c");
  same("a >> b >> c", "(a >> b) >> c");
  same("p ? q : r ? s : t", "p ? q : (r ? s : t)");
}

TEST(SymParse, SubtractionIsAdditionOfANegatedTerm) {
  SymContext Ctx;
  EXPECT_EQ(parse(Ctx, "a - b"), parse(Ctx, "a + -b"));
  EXPECT_EQ(parse(Ctx, "-a"), parse(Ctx, "0 - a"));
  EXPECT_EQ(parse(Ctx, "a - a"), parse(Ctx, "0"));
  EXPECT_EQ(parse(Ctx, "a + a"), parse(Ctx, "2 * a"));
  EXPECT_EQ(parse(Ctx, "a + (a << 1)"), parse(Ctx, "3 * a"));
}

TEST(SymParse, RepeatedWideDigitsKeepTheirRadixSignAndDeclaredWidth) {
  SymContext C;
  for (unsigned Width : {65u, 129u, 513u}) {
    const auto Result = parse(
        C, "-10 + 0x10 + 0b10 + 10 - 0x10 + (-10) + (-10#5) + 0b10", Width);
    EXPECT_EQ(Result, C.mkConst(Width, 16));
  }
}

TEST(SymParse, WideDecimalLiteralsAccumulateAtTheirDeclaredWidth) {
  SymContext C;
  for (size_t Digits : {19u, 20u, 37u, 38u, 39u, 310u, 617u}) {
    std::string Text;
    for (size_t I = 0; I < Digits; ++I)
      Text += char('9' - I % 10);
    const llvm::APInt Exact(4 * Digits, Text, 10);
    for (unsigned W : {1u, 17u, 64u, 65u, 257u, 1025u}) {
      const auto Spelling =
          std::string(21, '0') + Text + "#" + std::to_string(W);
      const auto Expected = Exact.zextOrTrunc(W);
      EXPECT_EQ(parse(C, Spelling), C.mkConst(Expected));
      EXPECT_EQ(parse(C, "-" + Spelling), C.mkConst(-Expected));
    }
  }
}

TEST(SymParse, PackedDecimalGroupsKeepCarriesAndTokenBoundaries) {
  SymContext C;
  for (unsigned I = 0; I < 19; ++I) {
    SCOPED_TRACE(I);
    const std::string Digits = std::string(76 + I, '9') + "0123456789";
    const llvm::APInt Exact(4 * Digits.size(), Digits, 10);
    for (unsigned W : {8u, 64u, 65u, 127u, 257u, 513u})
      EXPECT_EQ(C.constValue(parse(C, Digits + "+1", W)),
                Exact.zextOrTrunc(W) + 1);
    // A high digit can be insignificant to the value but never to the
    // syntax. This covers every byte lane of the block scanner.
    const auto Prefix = Digits.substr(0, 16 + I);
    for (char Bad : {char(0), ':', '@', 'A', char(0x80), char(0xff)}) {
      const auto R = parseSymExpr(C, Prefix + Bad + Digits, 8);
      EXPECT_FALSE(R.ok());
      EXPECT_EQ(R.ErrorOffset, Prefix.size());
    }
  }
}

TEST(SymParse, LongProductsAvoidRetainingEveryPrefix) {
  for (unsigned Width : {8u, 16u, 64u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext Ctx;
    std::string Text;
    constexpr unsigned Count = 256;
    for (unsigned I = 0; I < Count; ++I) {
      if (I)
        Text += '*';
      Text += "(x+" + std::to_string(2 * I + 1) + ")";
    }
    SymRef Product = parse(Ctx, Text, Width);
    ASSERT_EQ(Ctx.op(Product), SymOp::Mul);
    ASSERT_EQ(Ctx.numOperands(Product), Count);
    // One variable, one literal and sum per factor, and only the initial and
    // final products. Retaining all prefixes also retains quadratic operands.
    EXPECT_LE(Ctx.numNodes(), 2 * Count + 4);
    for (uint64_t I = 0; I < 32; ++I) {
      llvm::APInt X(Width, I);
      if (I & 1)
        X = ~X;
      llvm::APInt Want(Width, 1);
      for (unsigned K = 0; K < Count; ++K)
        Want *= X + llvm::APInt(Width, 2 * K + 1);
      EXPECT_EQ(Ctx.eval(Product, {X}), Want);
    }
  }
}

TEST(SymParse, ProductChainsKeepWidthBoundariesAndEarlierFolds) {
  SymContext Ctx;
  SymRef X = Ctx.mkVar("x", 8), Y = Ctx.mkVar("y", 8);
  SymRef Z = Ctx.mkVar("z", 8), W = Ctx.mkVar("w", 16);
  SymRef U = Ctx.mkVar("u", 8);
  SymRef Actual = parse(Ctx, "x#8*y#8*z#8*w#16*u#8");
  SymRef Expected =
      Ctx.mkMul({Ctx.mkZExt(Ctx.mkMul({X, Y, Z}), 16), W, Ctx.mkZExt(U, 16)});
  EXPECT_EQ(Actual, Expected);
  const std::pair<const char *, const char *> Cases[] = {
      {"a*b*c/d*e", "((a*b*c)/d)*e"},   {"a*b*c%d*e", "((a*b*c)%d)*e"},
      {"(a>>3)*8*b*c", "(a&-8)*b*c"},   {"8*(a>>3)*b*c", "(a&-8)*b*c"},
      {"(a>>3)*2*4*b*c", "(a&-8)*b*c"}, {"a*b*0*(c>>3)*8", "0"},
      {"a*b*c+d*e", "(a*b*c)+(d*e)"}};
  for (auto [Input, Want] : Cases)
    EXPECT_EQ(parse(Ctx, Input), parse(Ctx, Want)) << Input;
  for (const char *Text : {"a*b*c*", "a*b*c**d"})
    EXPECT_FALSE(parseSymExpr(Ctx, Text, W32).ok()) << Text;
}

//===----------------------------------------------------------------------===//
// Leaves
//===----------------------------------------------------------------------===//

TEST(SymParse, LiteralsAcceptEveryRadixAndWrapToTheParseWidth) {
  SymContext Ctx;
  EXPECT_EQ(parse(Ctx, "255"), Ctx.mkConst(W32, 255));
  EXPECT_EQ(parse(Ctx, "0xff"), Ctx.mkConst(W32, 255));
  EXPECT_EQ(parse(Ctx, "0XFF"), Ctx.mkConst(W32, 255));
  EXPECT_EQ(parse(Ctx, "0b11111111"), Ctx.mkConst(W32, 255));
  EXPECT_EQ(parse(Ctx, "0"), Ctx.mkZero(W32));

  // Values are taken modulo the width they are created at.
  EXPECT_EQ(parse(Ctx, "256", 8), Ctx.mkZero(8));
  EXPECT_EQ(parse(Ctx, "-1"), Ctx.mkOnes(W32));
  // A literal too wide for a machine word is still exact.
  EXPECT_EQ(parse(Ctx, "0x10000000000000000", 256),
            Ctx.mkConst(llvm::APInt(256, 1).shl(64)));
}

TEST(SymParse, LiteralWordBoundariesPreserveTruncationAndZeroExtension) {
  for (uint32_t Width : {1u, 8u, 63u, 64u, 65u, 128u, 257u}) {
    SCOPED_TRACE(Width);
    SymContext Ctx;
    for (const char *Text : {"18446744073709551615", "0xffffffffffffffff",
                             "0b11111111111111111111111111111111"
                             "11111111111111111111111111111111"})
      EXPECT_EQ(Ctx.constValue(parse(Ctx, Text, Width)),
                llvm::APInt::getAllOnes(64).zextOrTrunc(Width));
    for (const char *Text : {"18446744073709551616", "0x10000000000000000"})
      EXPECT_EQ(Ctx.constValue(parse(Ctx, Text, Width)),
                llvm::APInt::getOneBitSet(65, 64).zextOrTrunc(Width));
    EXPECT_EQ(Ctx.constValue(parse(Ctx, "000000000000000000000000003", Width)),
              llvm::APInt(64, 3).zextOrTrunc(Width));
  }
}

TEST(SymParse, PowerOfTwoRadicesKeepOnlyDeclaredLimbsAndRoundTripEveryNibble) {
  SymContext C;
  // Bits 64..127 are zero and must retain all sixteen hex places.
  const std::string Hex = "1aBcDeF01234567890000000000000000fEdCbA9876543210";
  const llvm::APInt Expected(193, Hex, 16);
  std::string Binary;
  for (unsigned I = Expected.getBitWidth(); I; --I)
    Binary.push_back(Expected[I - 1] ? '1' : '0');
  for (unsigned W : {1u, 63u, 64u, 65u, 126u, 128u, 129u, 191u, 193u, 513u}) {
    SCOPED_TRACE(W);
    const auto Word = Expected.zextOrTrunc(W);
    const auto Suffix = "#" + std::to_string(W);
    const auto Value = C.mkConst(Word);
    EXPECT_EQ(parse(C, "0X000" + Hex + Suffix), Value);
    EXPECT_EQ(parse(C, "0B000" + Binary + Suffix), Value);
    EXPECT_EQ(parse(C, C.toString(Value), W), Value);
  }
  EXPECT_EQ(C.toString(C.mkConst(Expected.zext(257))),
            "0x1ABCDEF01234567890000000000000000FEDCBA9876543210");
}

TEST(SymParse, WideHexDigitsKeepEveryLaneAndCanonicalCase) {
  constexpr char Upper[] = "0123456789ABCDEF";
  constexpr char Mixed[] = "0123456789aBcDeF";
  SymContext C;
  for (unsigned Offset = 0; Offset < 16; ++Offset) {
    SCOPED_TRACE(Offset);
    std::string Digits = "1", Canonical = "0x1";
    for (unsigned I = 0; I < 48; ++I) {
      const unsigned Digit = (I + Offset) % 16;
      Digits.push_back(Mixed[Digit]);
      Canonical.push_back(Upper[Digit]);
    }
    const auto Value = parse(C, std::string(Offset, ' ') + "0X" + Digits, 199);
    EXPECT_EQ(C.constValue(Value), llvm::APInt(199, Digits, 16));
    EXPECT_EQ(C.toString(Value), Canonical);
  }
}

TEST(SymParse, PrintsSolidHexLimbsBetweenMixedDigits) {
  SymContext C;
  for (unsigned N : {0u, 1u, 15u}) {
    SCOPED_TRACE(N);
    const auto Digits = std::string(N, '2') + "FFFFFFFFFFFFFFFF" +
                        "0000000000000000" + "0123456789ABCDEF";
    const unsigned W = 4 * Digits.size() + 1;
    const auto V = C.mkConst(llvm::APInt(W, Digits, 16));
    EXPECT_EQ(C.toString(V), "0x" + Digits);
    EXPECT_EQ(C.toString(C.mkNeg(V)), "-0x" + Digits);
  }
}

TEST(SymParse, RepeatedHexLimbsRespectBothHalvesAndTheLeadingFragment) {
  const std::string Block = "00aBcDEfABCDEf01";
  for (unsigned I = 0; I < Block.size(); ++I) {
    SCOPED_TRACE(I);
    auto Different = Block;
    Different[I] = Block[I] == '0' ? 'f' : '0';
    std::string Digits = Block + Block + Different + Block + Block;
    Digits.insert(0, I, 'B');
    llvm::APInt Exact(4 * Digits.size(), Digits, 16);
    for (unsigned Width : {129u, 191u, 257u, 319u, 320u, 321u, 513u}) {
      SCOPED_TRACE(Width);
      SymContext C;
      EXPECT_EQ(C.constValue(parse(C, "0X" + Digits, Width)),
                Exact.zextOrTrunc(Width));
    }
  }
}

TEST(SymParse, WideHexScanStopsAtTheFirstNonDigitInEveryLane) {
  for (unsigned I = 0; I < 32; ++I) {
    const std::string Left = "0x1" + std::string(I, 'A');
    const std::string Right = "0xF" + std::string(32 - I, 'f');
    SymContext C;
    EXPECT_EQ(C.constValue(parse(C, Left + "+" + Right, 193)),
              llvm::APInt(193, llvm::StringRef(Left).drop_front(2), 16) +
                  llvm::APInt(193, llvm::StringRef(Right).drop_front(2), 16));
    for (char Bad :
         {char(0), ':', '@', 'G', '`', 'g', char(0x80), char(0xff)}) {
      auto Spelling = Left + Bad + "1234567890abcdef";
      const auto R = parseSymExpr(C, Spelling, 193);
      EXPECT_FALSE(R.ok());
      EXPECT_EQ(R.ErrorOffset, Left.size());
    }
  }
}

TEST(SymParse, AWidthSuffixOverridesTheParseWidth) {
  SymContext Ctx;
  EXPECT_EQ(Ctx.width(parse(Ctx, "255#8")), 8u);
  EXPECT_EQ(parse(Ctx, "255#8"), Ctx.mkConst(8, 255));
  EXPECT_EQ(parse(Ctx, "-1#8"), Ctx.mkOnes(8));
  EXPECT_EQ(Ctx.width(parse(Ctx, "x#64")), 64u);
  EXPECT_EQ(parse(Ctx, "x#64"), Ctx.mkVar("x", 64));
}

TEST(SymParse, IdentifiersCarryTheNamesADecompilerGenerates) {
  SymContext Ctx;
  EXPECT_EQ(parse(Ctx, "loc.4010a0"), Ctx.mkVar("loc.4010a0", W32));
  EXPECT_EQ(parse(Ctx, "arg$1"), Ctx.mkVar("arg$1", W32));
  EXPECT_EQ(parse(Ctx, "_v0"), Ctx.mkVar("_v0", W32));
}

//===----------------------------------------------------------------------===//
// Width handling
//===----------------------------------------------------------------------===//

TEST(SymParse, MixedWidthOperandsAreWidenedLikeC) {
  SymContext Ctx;
  SymRef E = parse(Ctx, "x#8 + y#32");
  EXPECT_EQ(Ctx.width(E), 32u);
  EXPECT_EQ(E,
            Ctx.mkAdd(Ctx.mkZExt(Ctx.mkVar("x", 8), W32), Ctx.mkVar("y", W32)));
}

TEST(SymParse, AConditionThatIsNotOneBitIsComparedAgainstZero) {
  SymContext Ctx;
  SymRef X = Ctx.mkVar("x", W32);
  EXPECT_EQ(parse(Ctx, "x ? 1 : 0"),
            Ctx.mkIte(Ctx.mkNe(X, Ctx.mkZero(W32)), Ctx.mkConst(W32, 1),
                      Ctx.mkZero(W32)));
  // `!` is logical and `~` is bitwise, so they part company above one bit.
  EXPECT_EQ(parse(Ctx, "!x"), Ctx.mkEq(X, Ctx.mkZero(W32)));
  EXPECT_EQ(parse(Ctx, "~x"), Ctx.mkNot(X));
  EXPECT_EQ(Ctx.width(parse(Ctx, "!x")), 1u);
  EXPECT_EQ(Ctx.width(parse(Ctx, "~x")), 32u);
}

//===----------------------------------------------------------------------===//
// Call forms
//===----------------------------------------------------------------------===//

TEST(SymParse, CallsCoverTheOperatorsCHasNoSpellingFor) {
  SymContext Ctx;
  SymRef X = Ctx.mkVar("x", W32);
  SymRef Y = Ctx.mkVar("y", W32);

  EXPECT_EQ(parse(Ctx, "sdiv(x, y)"), Ctx.mkSDiv(X, Y));
  EXPECT_EQ(parse(Ctx, "srem(x, y)"), Ctx.mkSRem(X, Y));
  EXPECT_EQ(parse(Ctx, "ashr(x, y)"), Ctx.mkAShr(X, Y));
  EXPECT_EQ(parse(Ctx, "rol(x, y)"), Ctx.mkRol(X, Y));
  EXPECT_EQ(parse(Ctx, "slt(x, y)"), Ctx.mkSlt(X, Y));
  EXPECT_EQ(parse(Ctx, "sgt(x, y)"), Ctx.mkSlt(Y, X));
  EXPECT_EQ(parse(Ctx, "ite(x < y, x, y)"), Ctx.mkIte(Ctx.mkUlt(X, Y), X, Y));
  EXPECT_EQ(parse(Ctx, "x < y ? x : y"), Ctx.mkIte(Ctx.mkUlt(X, Y), X, Y));

  // The variadic forms are how a rewrite rule names a flattened operand list.
  EXPECT_EQ(parse(Ctx, "xor(x, y, x)"), Y);
  EXPECT_EQ(parse(Ctx, "add(x, y)"), Ctx.mkAdd(X, Y));
}

TEST(SymParse, BitCountsAreNotValuesInTheSurroundingWidth) {
  SymContext Narrow;
  // The `256` here has to mean 256 even though the ambient word is 8 bits
  // wide, which is why the counts are parsed as plain integers rather than as
  // expressions that would wrap to the surrounding width.
  SymRef E = parse(Narrow, "zext(x, 256)", 8);
  EXPECT_EQ(Narrow.width(E), 256u);
  EXPECT_EQ(E, Narrow.mkZExt(Narrow.mkVar("x", 8), 256));

  SymContext Ctx;
  SymRef X = Ctx.mkVar("x", W32);
  EXPECT_EQ(Ctx.width(parse(Ctx, "extract(x, 8, 16)")), 16u);
  EXPECT_EQ(parse(Ctx, "extract(x, 8, 16)"), Ctx.mkExtract(X, 8, 16));
  EXPECT_EQ(parse(Ctx, "trunc(x, 8)"), Ctx.mkExtract(X, 0, 8));
  EXPECT_EQ(Ctx.width(parse(Ctx, "concat(a#8, b#8, c#8)")), 24u);
}

//===----------------------------------------------------------------------===//
// Diagnostics
//===----------------------------------------------------------------------===//

TEST(SymParse, MalformedInputIsADiagnosticRatherThanACrash) {
  EXPECT_NE(errorOf("(a + b").find("expected ')'"), std::string::npos);
  EXPECT_NE(errorOf("a +").find("expected an expression"), std::string::npos);
  EXPECT_NE(errorOf("").find("expected an expression"), std::string::npos);
  EXPECT_NE(errorOf("a b").find("unexpected"), std::string::npos);
  EXPECT_NE(errorOf("bogus(a)").find("unknown function"), std::string::npos);
  EXPECT_NE(errorOf("not(a, b)").find("takes 1 argument"), std::string::npos);
  EXPECT_NE(errorOf("zext(x, 0)").find("width"), std::string::npos);
  EXPECT_NE(errorOf("zext(x#32, 8)").find("must not narrow"),
            std::string::npos);
  EXPECT_NE(errorOf("extract(x, 30, 8)").find("does not fit"),
            std::string::npos);
  EXPECT_NE(errorOf("a @ b").find("unexpected"), std::string::npos);

  // A name reused at a second width would trip mkVar's assertion, so the
  // parser has to catch it first.
  EXPECT_NE(errorOf("x#8 + x#16").find("already declared"), std::string::npos);

  // Deep nesting is bounded rather than left to overflow the stack.
  std::string Deep(4096, '(');
  Deep += "a";
  EXPECT_NE(errorOf(Deep).find("nests too deeply"), std::string::npos);
}

TEST(SymParse, RepeatedProductFieldsHonorDepthAndReportTheOriginalToken) {
  const std::string Field = "zext(extract((a+b),2,3),16)";
  const std::string Product = "a*b*c*" + Field + "*" + Field;
  SymParseOptions Options;
  Options.MaxNesting = 3;
  SymContext Ctx;
  const auto Good = parseSymExpr(Ctx, Product, 16, Options);
  ASSERT_TRUE(Good.ok()) << Good.Error;
  const auto A = Ctx.mkVar("a", 16), B = Ctx.mkVar("b", 16);
  const auto F = Ctx.mkZExt(Ctx.mkExtract(Ctx.mkAdd(A, B), 2, 3), 16);
  EXPECT_EQ(Good.Root, Ctx.mkMul({A, B, Ctx.mkVar("c", 16), F, F}));

  const auto LongField =
      "zext(" + std::string(80, ' ') + "extract((a+b),2,3),16)";
  const auto Long =
      parseSymExpr(Ctx, "a*b*c*" + LongField + "*" + Field, 16, Options);
  ASSERT_TRUE(Long.ok()) << Long.Error;
  EXPECT_EQ(Long.Root, Good.Root);

  const auto Deep =
      parseSymExpr(Ctx, Product + "*(" + Field + ")", 16, Options);
  EXPECT_FALSE(Deep.ok());
  EXPECT_NE(Deep.Error.find("nests too deeply"), std::string::npos);
  const auto BadText = Product + "*extract((a+b),2,?)";
  const auto Bad = parseSymExpr(Ctx, BadText, 16, Options);
  EXPECT_FALSE(Bad.ok());
  EXPECT_EQ(Bad.ErrorOffset, BadText.find('?'));
  EXPECT_FALSE(parseSymExpr(Ctx, Product + "*varid(100)", 16, Options).ok());
}

TEST(SymParse, LongProductCallsWithSharedPrefixesKeepExactSpellingAndDepth) {
  SymContext C;
  const std::string Prefix = "zext(" + std::string(80, ' ') + "extract((a+b),";
  const auto X = Prefix + "1,3),16)";
  const auto Y = Prefix + "2,3),16)";
  const auto Z = Prefix + "10,3),16)";
  const auto Product = "a*b*c*" + X + "*" + Y + "*" + Z + "*" + Y + "*" + X;
  SymParseOptions Options;
  Options.MaxNesting = 3;
  const auto R = parseSymExpr(C, Product, 16, Options);
  ASSERT_TRUE(R.ok()) << R.Error;
  const auto A = C.mkVar("a", 16), B = C.mkVar("b", 16), V = C.mkAdd(A, B);
  auto field = [&](unsigned Low) {
    return C.mkZExt(C.mkExtract(V, Low, 3), 16);
  };
  EXPECT_EQ(R.Root, C.mkMul({A, B, C.mkVar("c", 16), field(1), field(2),
                             field(10), field(2), field(1)}));

  const auto Invalid = Product + "*" + Prefix + "2,?),16)";
  const auto Error = parseSymExpr(C, Invalid, 16, Options);
  ASSERT_FALSE(Error.ok());
  EXPECT_EQ(Error.ErrorOffset, Invalid.find('?'));
  const auto Deep = parseSymExpr(C, Product + "*(" + Y + ")", 16, Options);
  ASSERT_FALSE(Deep.ok());
  EXPECT_NE(Deep.Error.find("nests too deeply"), std::string::npos);
}

TEST(SymParse, CallerOwnsTheNestingAndWidthPolicy) {
  SymContext Ctx;

  SymParseOptions Tight;
  Tight.MaxNesting = 2;
  Tight.MaxWidth = 64;
  EXPECT_FALSE(parseSymExpr(Ctx, "(((a)))", W32, Tight).ok());
  EXPECT_FALSE(parseSymExpr(Ctx, "a#65", W32, Tight).ok());

  SymParseOptions Unbounded = SymParseOptions::unlimited();
  std::string Deep(1024, '(');
  Deep += "a";
  Deep.append(1024, ')');
  SymParseResult DeepResult = parseSymExpr(Ctx, Deep, W32, Unbounded);
  ASSERT_TRUE(DeepResult.ok()) << DeepResult.Error;
  EXPECT_EQ(DeepResult.Root, Ctx.mkVar("a", W32));

  SymParseResult Wide = parseSymExpr(Ctx, "wide#65537", W32, Unbounded);
  ASSERT_TRUE(Wide.ok()) << Wide.Error;
  EXPECT_EQ(Ctx.width(Wide.Root), 65537u);
}

TEST(SymParse, ErrorOffsetPointsAtTheOffendingToken) {
  SymContext Ctx;
  SymParseResult R = parseSymExpr(Ctx, "a + bogus(b)", W32);
  ASSERT_FALSE(R.ok());
  EXPECT_EQ(R.ErrorOffset, 4u);
}

//===----------------------------------------------------------------------===//
// Printing
//===----------------------------------------------------------------------===//

TEST(SymParse, PrintingPrefersTheShortSpelling) {
  SymContext Ctx;
  SymRef X = Ctx.mkVar("x", W32);
  SymRef Y = Ctx.mkVar("y", W32);

  EXPECT_EQ(Ctx.toString(Ctx.mkSub(X, Y)), "x - y");
  EXPECT_EQ(Ctx.toString(Ctx.mkNeg(X)), "-x");
  EXPECT_EQ(Ctx.toString(Ctx.mkAdd(X, Ctx.mkConst(W32, 1))), "1 + x");
  EXPECT_EQ(Ctx.toString(Ctx.mkSub(X, Ctx.mkConst(W32, 1))), "-1 + x");
  EXPECT_EQ(Ctx.toString(Ctx.mkNot(X)), "~x");
  // A predicate is one bit wide, so its wider operands are the ones that leave
  // the ambient width and have to say so.  That is not noise: which width a
  // comparison happens at is not otherwise recoverable from the text.
  EXPECT_EQ(Ctx.toString(Ctx.mkNe(X, Y)), "x#32 != y#32");
  EXPECT_EQ(Ctx.toString(Ctx.mkOnes(W32)), "-1");
  // Small numbers read as quantities, large ones as masks.
  EXPECT_EQ(Ctx.toString(Ctx.mkConst(W32, 42)), "42");
  EXPECT_EQ(Ctx.toString(Ctx.mkConst(W32, 0xDEADBEEF)), "-0x21524111");
  EXPECT_EQ(Ctx.toString(Ctx.mkConst(W32, 0x7FFFFFFF)), "0x7FFFFFFF");
}

TEST(SymParse, PrintingUsesBinarySubtractionForAnEarlierNegativeProduct) {
  for (uint32_t Width : {8u, 32u, 128u}) {
    SymContext Ctx;
    SymRef X = Ctx.mkVar("x", Width);
    SymRef Negative = Ctx.mkNeg(X);
    SymRef Y = Ctx.mkVar("y", Width);
    SymRef Z = Ctx.mkVar("z", Width);
    SymRef Sum = Ctx.mkAdd(Negative, Ctx.mkOr(Y, Z));
    EXPECT_EQ(Ctx.toString(Sum), "(y | z) - x");
    auto Parsed = parseSymExpr(Ctx, Ctx.toString(Sum), Width);
    ASSERT_TRUE(Parsed.ok());
    EXPECT_EQ(Parsed.Root, Sum);

    SymRef Grouped = Ctx.mkNeg(Ctx.mkUDiv(X, Y));
    SymRef Later = Ctx.mkXor(Y, Z);
    Sum = Ctx.mkAdd(Grouped, Later);
    EXPECT_EQ(Ctx.toString(Sum), "(y ^ z) - (x / y)");
    Parsed = parseSymExpr(Ctx, Ctx.toString(Sum), Width);
    ASSERT_TRUE(Parsed.ok());
    EXPECT_EQ(Parsed.Root, Sum);
  }
}

TEST(SymParse, PrintingBracketsExactlyWhereRegroupingWouldChangeMeaning) {
  SymContext Ctx;
  SymRef X = Ctx.mkVar("x", W32);
  SymRef Y = Ctx.mkVar("y", W32);
  SymRef Z = Ctx.mkVar("z", W32);

  // Operands of a commutative operator come out in node order, which is why
  // the compound one trails here rather than leading.
  EXPECT_EQ(Ctx.toString(Ctx.mkMul(Ctx.mkAdd(X, Y), Z)), "z * (x + y)");
  EXPECT_EQ(Ctx.toString(Ctx.mkAnd(Ctx.mkOr(X, Y), Z)), "z & (x | y)");
  // `&` already binds tighter than `|`, so this needs nothing.
  EXPECT_EQ(Ctx.toString(Ctx.mkOr(Ctx.mkAnd(X, Y), Z)), "z | x & y");
  EXPECT_EQ(Ctx.toString(Ctx.mkNot(Ctx.mkAdd(X, Y))), "~(x + y)");

  // Division shares multiplication's strength without associating with it, so
  // a quotient inside a product cannot be left bare.
  EXPECT_EQ(Ctx.toString(Ctx.mkMul(Ctx.mkUDiv(X, Y), Z)), "z * (x / y)");
  EXPECT_EQ(Ctx.toString(Ctx.mkNeg(Ctx.mkUDiv(X, Y))), "-(x / y)");
  EXPECT_EQ(Ctx.toString(Ctx.mkUDiv(Ctx.mkNeg(X), Y)), "-x / y");
}

TEST(SymParse, PrintingAnnotatesOnlyTheLeavesThatLeaveTheAmbientWidth) {
  SymContext Ctx;
  SymRef X8 = Ctx.mkVar("x", 8);
  SymRef Y32 = Ctx.mkVar("y", W32);

  // Root width 32, so the 8-bit leaf is the one that needs saying.
  EXPECT_EQ(Ctx.toString(Ctx.mkAdd(Ctx.mkZExt(X8, W32), Y32)),
            "y + zext(x#8, 32)");
  // Root width 1: now the 32-bit operands are the exceptional ones.
  EXPECT_EQ(Ctx.toString(Ctx.mkUlt(Y32, Ctx.mkConst(W32, 10))), "y#32 < 10#32");
}

//===----------------------------------------------------------------------===//
// The round trip
//===----------------------------------------------------------------------===//

void expectRoundTrip(SymContext &Ctx, SymRef R) {
  std::string Text = Ctx.toString(R);
  SymParseResult Back = parseSymExpr(Ctx, Text, Ctx.width(R));
  ASSERT_TRUE(Back.ok()) << Text << ": " << Back.Error;
  EXPECT_EQ(Back.Root, R) << "printed as: " << Text
                          << "\n  reparsed as: " << Ctx.toString(Back.Root);
}

TEST(SymParse, StructuredInputRoundTripPreservesExactIdentity) {
  SymContext Ctx;
  SymRef Input = Ctx.mkInputVar(
      "reg$0", W32, SymInputOrigin{SymInputKind::Register, 0, 4, 0});
  expectRoundTrip(Ctx, Input);

  SymRef Other = Ctx.mkInputVar(
      "reg$0", W32, SymInputOrigin{SymInputKind::Register, 8, 4, 0});
  EXPECT_NE(Ctx.toString(Input), Ctx.toString(Other));
  expectRoundTrip(Ctx, Input);
  expectRoundTrip(Ctx, Other);
  SymParseResult Ambiguous = parseSymExpr(Ctx, "reg$0", W32);
  ASSERT_FALSE(Ambiguous.ok());
  EXPECT_NE(Ambiguous.Error.find("more than one symbolic variable"),
            std::string::npos);

  SymContext Mixed;
  SymRef Plain = Mixed.mkVar("shared", W32);
  SymRef Structured = Mixed.mkInputVar(
      "shared", W32, SymInputOrigin{SymInputKind::Register, 0, 4, 0});
  expectRoundTrip(Mixed, Plain);
  expectRoundTrip(Mixed, Structured);
  EXPECT_FALSE(parseSymExpr(Mixed, "shared", W32).ok());

  SymRef NonIdentifier = Mixed.mkVar("not a token", W32);
  EXPECT_NE(Mixed.toString(NonIdentifier), "not a token");
  expectRoundTrip(Mixed, NonIdentifier);
}

TEST(SymParse, LargeSharedFragmentsKeepPrecedenceAfterTableGrowth) {
  for (unsigned Gap : {0u, 65u})
    for (unsigned Width : {32u, 64u, 257u}) {
      SCOPED_TRACE(::testing::Message() << Width << ':' << Gap);
      SymContext Ctx;
      const auto X = Ctx.mkVar("x", Width);
      auto Root = X;
      std::string Expected = "x";
      for (unsigned I = 2; I < 99; ++I) {
        // Unreachable nodes keep source handles distinct from compact slots.
        for (unsigned J = 0; J < Gap; ++J)
          (void)Ctx.mkConst(Width, 10000 + I * Gap + J);
        Root = Ctx.mkUDiv(Root, Ctx.mkAdd(X, Ctx.mkConst(Width, I)));
        Expected += " / (" + std::to_string(I) + " + x)";
      }
      EXPECT_EQ(Ctx.toString(Root), Expected);
      expectRoundTrip(Ctx, Root);
      // A second rendering must own its fragments independently of the first.
      EXPECT_EQ(Ctx.toString(Root), Expected);
    }
}

TEST(SymParse, HandWrittenShapesSurviveTheRoundTrip) {
  SymContext Ctx;
  static constexpr const char *Cases[] = {
      "x",
      "0x1234",
      "-1",
      "x + y",
      "x - y - z",
      "x * (y + z)",
      "(x ^ y) + 2 * (x & y)",
      "(x | y) - (x & y)",
      "~(x & y) | ~(x | y)",
      "x < y ? x - y : y - x",
      "a && b || !c",
      "x >> y << z",
      "ashr(sdiv(x, y), srem(x, y))",
      "rol(x, 3) ^ ror(y, 5)",
      "concat(extract(x, 0, 8), extract(x, 24, 8))",
      "zext(extract(x, 8, 8), 32) * 3",
      "sext(trunc(x, 16), 32)",
      "slt(x, y) ? sle(y, x) : x == y",
      "p#8 + q#8 == 0#8",
      "(x + 1) * (x + 2) * (x + 3)",
  };
  for (const char *C : Cases) {
    SymParseResult R = parseSymExpr(Ctx, C, W32);
    ASSERT_TRUE(R.ok()) << C << ": " << R.Error;
    expectRoundTrip(Ctx, R.Root);
  }
}

/// Builds random well-formed expressions at one width, so the round trip is
/// exercised over operator combinations nobody thought to write down.
class ExprGen {
public:
  ExprGen(SymContext &Ctx, uint32_t Width, uint64_t Seed)
      : Ctx(Ctx), Width(Width), Rng(Seed) {}

  SymRef word(unsigned Depth) {
    if (Depth == 0 || pick(5) == 0)
      return leaf();
    switch (pick(14)) {
    case 0:
      return Ctx.mkAdd(word(Depth - 1), word(Depth - 1));
    case 1:
      return Ctx.mkSub(word(Depth - 1), word(Depth - 1));
    case 2:
      return Ctx.mkMul(word(Depth - 1), word(Depth - 1));
    case 3:
      return Ctx.mkAnd(word(Depth - 1), word(Depth - 1));
    case 4:
      return Ctx.mkOr(word(Depth - 1), word(Depth - 1));
    case 5:
      return Ctx.mkXor(word(Depth - 1), word(Depth - 1));
    case 6:
      return Ctx.mkNot(word(Depth - 1));
    case 7:
      return Ctx.mkNeg(word(Depth - 1));
    case 8:
      return Ctx.mkShl(word(Depth - 1), word(Depth - 1));
    case 9:
      return Ctx.mkLShr(word(Depth - 1), word(Depth - 1));
    case 10:
      return Ctx.mkAShr(word(Depth - 1), word(Depth - 1));
    case 11:
      return Ctx.mkUDiv(word(Depth - 1), word(Depth - 1));
    case 12:
      return Ctx.mkRor(word(Depth - 1), word(Depth - 1));
    default:
      return Ctx.mkIte(bit(Depth - 1), word(Depth - 1), word(Depth - 1));
    }
  }

  SymRef bit(unsigned Depth) {
    switch (pick(6)) {
    case 0:
      return Ctx.mkEq(word(Depth), word(Depth));
    case 1:
      return Ctx.mkNe(word(Depth), word(Depth));
    case 2:
      return Ctx.mkUlt(word(Depth), word(Depth));
    case 3:
      return Ctx.mkUle(word(Depth), word(Depth));
    case 4:
      return Ctx.mkSlt(word(Depth), word(Depth));
    default:
      return Ctx.mkSle(word(Depth), word(Depth));
    }
  }

private:
  unsigned pick(unsigned N) { return unsigned(Rng() % N); }

  SymRef leaf() {
    if (pick(3) == 0) {
      // A spread of magnitudes, so both the decimal and the hex spellings and
      // the negative form all get exercised.
      static constexpr uint64_t Interesting[] = {
          0, 1, 2, 3, 7, 42, 255, 9999, 10000, 0x1234, 0xDEADBEEF, ~0ull};
      uint64_t V = Interesting[pick(std::size(Interesting))];
      return Ctx.mkConst(Width, V);
    }
    static constexpr const char *Names[] = {"a", "b", "c", "d", "e"};
    return Ctx.mkVar(Names[pick(std::size(Names))], Width);
  }

  SymContext &Ctx;
  uint32_t Width;
  std::mt19937_64 Rng;
};

TEST(SymParse, PairedPrintingRetainsBothRootsAndTheirAmbientWidths) {
  SymContext Ctx;
  const auto Shared = parseSymExpr(Ctx, "(x + y) ^ (x & y)", 32).Root;
  ASSERT_TRUE(Shared);
  const auto Left = Ctx.mkNot(Shared);
  const auto Right = Ctx.mkSub(Ctx.mkConst(32, 3), Shared);
  const auto Narrow = Ctx.mkExtract(Shared, 3, 8);
  const SymRef Roots[] = {Shared, Left, Right, Narrow, Ctx.mkConst(32, 5), {}};
  for (auto A : Roots)
    for (auto B : Roots) {
      const auto [First, Second] = printSymExprPair(Ctx, A, B);
      EXPECT_EQ(First, Ctx.toString(A));
      EXPECT_EQ(Second, Ctx.toString(B));
    }
}

TEST(SymParse, PairedPrintingPreservesSharedFragmentsAcrossDenseAndSparseIDs) {
  for (const unsigned Padding : {0u, 2048u}) {
    SymContext Ctx;
    const auto X = Ctx.mkVar("x", 32), Y = Ctx.mkVar("y", 32);
    for (unsigned I = 0; I < Padding; ++I)
      Ctx.mkConst(32, 4096 + I);
    auto Shared = X;
    for (unsigned I = 1; I <= 64; ++I)
      Shared = Ctx.mkXor(Ctx.mkAdd(Shared, Ctx.mkConst(32, I)), Y);
    const auto Outer = Ctx.mkAnd(Shared, Ctx.mkAdd(X, Y));
    for (auto [A, B] : {std::pair{Outer, Shared}, std::pair{Shared, Outer}}) {
      const auto [Left, Right] = printSymExprPair(Ctx, A, B);
      EXPECT_EQ(parseSymExpr(Ctx, Left, 32).Root, A);
      EXPECT_EQ(parseSymExpr(Ctx, Right, 32).Root, B);
    }
  }
}

TEST(SymParse, RandomExpressionsSurviveTheRoundTrip) {
  for (uint32_t Width : {1u, 8u, 32u, 64u, 256u}) {
    SymContext Ctx;
    ExprGen Gen(Ctx, Width, 0x5EED0000u + Width);
    for (unsigned I = 0; I < 400; ++I) {
      SymRef R = (I % 8 == 0) ? Gen.bit(3) : Gen.word(4);
      ASSERT_NO_FATAL_FAILURE(expectRoundTrip(Ctx, R))
          << "width " << Width << ", case " << I;
    }
  }
}

} // namespace

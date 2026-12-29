//===- SymParseLexerTests.cpp - Symbolic token boundary contracts
//-----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check maximal munch, progress, and diagnostics for symbolic punctuators.

#include "../../lib/symbolic/parse/SymParseDetail.h"
#include "gtest/gtest.h"

#include <string>
#include <string_view>

using namespace neverd::symbolic;

namespace {

TEST(SymParseLexer, RepeatedLongCallsCheckTheFullTextAndItsNesting) {
  const std::string Prefix = "ror(" + std::string(80, ' ');
  const std::string A = Prefix + "rol(x,2),3)";
  const std::string B = Prefix + "rol(y,2),4)";
  SymParseOptions Options;
  Options.MaxNesting = 2;
  for (const auto &Fields : {A + "*" + B, B + "*" + A}) {
    const auto Product = "x*y*z*" + Fields + "*" + A;
    for (const auto &Text : {Product, Product + " * (" + A + ")",
                             Product + "*" + Prefix + "rol(x,2),!]",
                             Product + "*" + A.substr(0, A.size() - 1)}) {
      SymContext Plain, Reused;
      const auto Expected =
          detail::Parser(Plain, Text, 16, Options, false).run();
      const auto Actual = detail::Parser(Reused, Text, 16, Options).run();
      EXPECT_EQ(Actual.ok(), Text == Product);
      ASSERT_EQ(Expected.ok(), Actual.ok());
      if (Actual.ok())
        EXPECT_EQ(Plain.toString(Expected.Root), Reused.toString(Actual.Root));
      else {
        EXPECT_EQ(Expected.Error, Actual.Error);
        EXPECT_EQ(Expected.ErrorOffset, Actual.ErrorOffset);
      }
    }
  }
}

TEST(SymParseLexer, NestedProductOperandsRespectSpellingAndDepth) {
  // The calls share a long prefix but only the innermost (a+b*c) repeats.
  const auto Call = "ror(" + std::string(72, ' ');
  const auto Prefix =
      "x*y*z*" + Call + "((a+b*c)^d),1)*" + Call + "((a+b*d)^e),2)*" + Call;
  const auto Valid = Prefix + "((a+b*c)^f),3)";
  const auto Deeper = Prefix + "(((a+b*c)^f)|g),3)";
  const auto Invalid = Prefix + "((a+b*c])^f),3)";
  SymParseOptions Options;
  Options.MaxNesting = 3;
  for (const auto &Text : {Valid, Deeper, Invalid}) {
    SymContext Plain, Reused;
    const auto Expected = detail::Parser(Plain, Text, 16, Options, false).run();
    const auto Actual = detail::Parser(Reused, Text, 16, Options).run();
    ASSERT_EQ(Actual.ok(), Text == Valid);
    ASSERT_EQ(Expected.ok(), Actual.ok());
    if (Actual.ok()) {
      EXPECT_EQ(Plain.toString(Expected.Root), Reused.toString(Actual.Root));
    } else {
      EXPECT_EQ(Expected.Error, Actual.Error);
      EXPECT_EQ(Expected.ErrorOffset, Actual.ErrorOffset);
      EXPECT_EQ(Actual.ErrorOffset,
                Text == Deeper ? Text.rfind("(a+b*c)") : Text.find(']'));
    }
  }
}

TEST(SymParseLexer, RepeatedScalesKeepTheirSignDelimiterAndDepth) {
  const std::string Product = "x*y*(-17)*(17)*(-17)";
  const auto Valid = Product + "*(17)*(-17)*(17)*(-17+1)*(-17#8)";
  const auto Deeper = Product + "*((-17))";
  const auto Invalid = Product + "*(-17]";
  SymParseOptions Options;
  Options.MaxNesting = 2;
  for (const auto &Text : {Valid, Deeper, Invalid}) {
    SymContext Plain, Reused;
    const auto Expected = detail::Parser(Plain, Text, 97, Options, false).run();
    const auto Actual = detail::Parser(Reused, Text, 97, Options).run();
    ASSERT_EQ(Actual.ok(), Text == Valid);
    ASSERT_EQ(Expected.ok(), Actual.ok());
    if (Actual.ok()) {
      EXPECT_EQ(Plain.toString(Expected.Root), Reused.toString(Actual.Root));
    } else {
      EXPECT_EQ(Expected.Error, Actual.Error);
      EXPECT_EQ(Expected.ErrorOffset, Actual.ErrorOffset);
      EXPECT_EQ(Actual.ErrorOffset,
                Text == Deeper ? Text.rfind('-') : Text.find(']'));
    }
  }
}

TEST(SymParseLexer, EveryPunctuationPairKeepsMaximalMunchAndOffsets) {
  const std::string Punctuation = "!\"#$%&'()*+,-./:;<=>?@[\\]^`{|}~";
  const std::string_view Pairs[] = {
      "<<", ">>", "<=", ">=", "==", "!=", "&&", "||"};
  for (char A : Punctuation)
    for (char B : Punctuation) {
      std::string Pair{A, B};
      const bool Combined = llvm::is_contained(Pairs, Pair);
      for (bool AtEnd : {false, true}) {
        std::string Text = " \t" + Pair + (AtEnd ? "" : " x");
        detail::Lexer Lex(Text);
        auto First = Lex.take();
        ASSERT_EQ(First.K, detail::Token::Punct);
        EXPECT_EQ(First.Offset, 2u);
        EXPECT_EQ(First.Text.str(), Combined ? Pair : Pair.substr(0, 1));
        if (!Combined) {
          auto Second = Lex.take();
          EXPECT_EQ(Second.K, detail::Token::Punct);
          EXPECT_EQ(Second.Offset, 3u);
          EXPECT_EQ(Second.Text.str(), Pair.substr(1));
        }
        if (!AtEnd) {
          auto Last = Lex.take();
          EXPECT_EQ(Last.K, detail::Token::Ident);
          EXPECT_EQ(Last.Text, "x");
          EXPECT_EQ(Last.Offset, 5u);
        }
        EXPECT_EQ(Lex.take().K, detail::Token::End);
        EXPECT_EQ(Lex.take().Offset, Text.size());
      }
    }
}

TEST(SymParseLexer, RepeatedAffineSumsKeepTheirClosingDelimiterAndDepth) {
  struct Form {
    const char *Prefix;
    const char *Closing;
    unsigned Depth;
  };
  constexpr Form Forms[]{{"(1+", ")", 3},
                         {"(1|(", "))", 4},
                         {"(1^(", "))", 4},
                         {"(65281&~(", "))", 5},
                         {"(65281^(65280&(", ")))", 5}};
  for (const auto &F : Forms) {
    const std::string Start = std::string(F.Prefix) +
                              "256*zext(extract(x,1,3),16)+" +
                              std::string(72, ' ') + "512*zext(extract(";
    const auto End = std::string("),16)") + F.Closing;
    const auto A = Start + "y,1,4" + End;
    const auto B = Start + "z,2,4" + End;
    SymParseOptions Options;
    Options.MaxNesting = F.Depth;
    for (const auto &Tail : {A + "*" + B, B + "*" + A}) {
      const auto Product = "3*" + A + "*" + B + "*" + Tail;
      for (const auto &Text : {Product, Product + "*(" + A + ")",
                               Product + "*" + Start + "z,?),16))",
                               Product + "*" + B.substr(0, B.size() - 1)}) {
        SymContext Plain, Reused;
        const auto Expected =
            detail::Parser(Plain, Text, 16, Options, false).run();
        const auto Actual = detail::Parser(Reused, Text, 16, Options).run();
        ASSERT_EQ(Actual.ok(), Text == Product);
        ASSERT_EQ(Actual.ok(), Expected.ok());
        if (Actual.ok())
          EXPECT_EQ(Plain.toString(Expected.Root),
                    Reused.toString(Actual.Root));
        else {
          EXPECT_EQ(Actual.ErrorOffset, Expected.ErrorOffset);
          EXPECT_EQ(Actual.Error, Expected.Error);
        }
      }
    }
  }
}

TEST(SymParseLexer, HexadecimalBlocksAcceptOnlyAsciiDigits) {
  const std::string_view Hex = "0123456789abcdefABCDEF";
  for (unsigned Lane = 0; Lane < 16; ++Lane) {
    for (unsigned Byte = 0; Byte < 256; ++Byte) {
      std::string Text = "0X" + std::string(39, 'a');
      const char C = static_cast<char>(Byte);
      Text[18 + Lane] = C;
      detail::Lexer Lex(Text);
      const auto N = Lex.take();
      ASSERT_EQ(N.K, detail::Token::Number);
      EXPECT_EQ(N.Digits.size(), Hex.find(C) == Hex.npos ? 16 + Lane : 39u)
          << Byte << " at lane " << Lane;
    }
  }
}

TEST(SymParseLexer, UnknownBytesAdvanceAndKeepParserDiagnostics) {
  for (unsigned Byte : {0u, 0x80u, 0xffu}) {
    std::string Text(1, static_cast<char>(Byte));
    detail::Lexer Lex(Text);
    auto Token = Lex.take();
    EXPECT_EQ(Token.K, detail::Token::Punct);
    EXPECT_EQ(Token.Text.size(), 1u);
    EXPECT_EQ(Token.Offset, 0u);
    EXPECT_EQ(Lex.take().K, detail::Token::End);
    EXPECT_EQ(Lex.take().Offset, 1u);
    SymContext C;
    auto Parsed = parseSymExpr(C, Text, 64);
    EXPECT_FALSE(Parsed.ok());
    EXPECT_EQ(Parsed.ErrorOffset, 0u);
  }
  for (const char *Text : {"x === y", "x !== y", "x &&& y", "x <== y"}) {
    SymContext C;
    auto Parsed = parseSymExpr(C, Text, 64);
    EXPECT_FALSE(Parsed.ok());
    EXPECT_EQ(Parsed.ErrorOffset, 4u) << Text;
  }
}

TEST(SymParseLexer, ReusedBooleanProductHeadsKeepNamesDepthAndWidening) {
  constexpr auto Limit =
      neverd::limits::symbolic::kSymParseProductSpellingBytes;
  const auto Prefix = "(src.0$lo^(" + std::string(Limit, ' ') + "field.$";
  const auto A = Prefix + "1&gate))", B = Prefix + "2&gate))";
  // Repeat the first parenthesized RHS immediately, then collide past the
  // spelling window with a different identifier.
  const auto Product = "k*" + A + "*" + A + "*" + B + "*" + B;
  auto Check = [&](const std::string &Text, size_t Offset = std::string::npos) {
    SCOPED_TRACE(Text);
    SymParseOptions Options;
    Options.MaxNesting = 2;
    SymContext Plain, Reused;
    const auto Expected = detail::Parser(Plain, Text, 8, Options, false).run();
    const auto Actual = detail::Parser(Reused, Text, 8, Options).run();
    ASSERT_EQ(Expected.ok(), Actual.ok());
    ASSERT_EQ(Actual.ok(), Offset == std::string::npos);
    ASSERT_EQ(Plain.numVars(), Reused.numVars());
    if (!Actual.ok()) {
      EXPECT_EQ(Expected.Error, Actual.Error);
      EXPECT_EQ(Expected.ErrorOffset, Actual.ErrorOffset);
      EXPECT_EQ(Actual.ErrorOffset, Offset);
      return;
    }
    ASSERT_EQ(Reused.numVars(), 6u);
    EXPECT_EQ(Reused.varInfo(2).Name, "field.$1");
    EXPECT_EQ(Reused.varInfo(4).Name, "field.$2");
    ASSERT_EQ(Reused.width(Actual.Root), 16u);
    EXPECT_EQ(Plain.toString(Expected.Root), Reused.toString(Actual.Root));
    // The 8-bit product wraps before the wide factor and the final A.
    const uint64_t Values[] = {13, 2, 5, 255, 7, 257};
    const unsigned Low = (13u * 7 * 7 * 5 * 5) & 255u;
    EXPECT_EQ(Reused.evalU64(Actual.Root, Values), (Low * 257 * 7) & 65535u);
  };
  Check(Product + "*wide#16*" + A);
  const auto Deeper = Product + "+(k*";
  Check(Deeper + A + ")", Deeper.size() + A.find('(', 1));
  const auto Changed = Product + "+k*" + Prefix + "1#16&gate))";
  Check(Changed, Changed.rfind("field.$1"));
  Check(Product + "#16", Product.size());
  const auto Broken = Product + "+k*" + Prefix + "2&gate])";
  Check(Broken, Broken.find(']'));
}

TEST(SymParseLexer, ReusedScalesLeaveTheFollowingTokenUntouched) {
  constexpr auto Limit =
      neverd::limits::symbolic::kSymParseProductSpellingBytes;
  const auto Head = "(-" + std::string(Limit - 3, '7');
  const auto Prefix = "x*y*" + Head + ")*" + Head + ")\t";
  for (unsigned W : {64u, 65u}) {
    auto Check = [W](const std::string &Text, size_t Depth,
                     size_t Offset = std::string::npos) {
      SCOPED_TRACE(Text);
      SymParseOptions Options;
      Options.MaxNesting = Depth;
      SymContext Plain, Reused;
      const auto Expected =
          detail::Parser(Plain, Text, W, Options, false).run();
      const auto Actual = detail::Parser(Reused, Text, W, Options).run();
      ASSERT_EQ(Expected.ok(), Actual.ok());
      ASSERT_EQ(Actual.ok(), Offset == std::string::npos);
      if (Actual.ok()) {
        EXPECT_EQ(Plain.toString(Expected.Root), Reused.toString(Actual.Root));
      } else {
        EXPECT_EQ(Expected.Error, Actual.Error);
        EXPECT_EQ(Expected.ErrorOffset, Actual.ErrorOffset);
        EXPECT_EQ(Actual.ErrorOffset, Offset);
      }
    };
    // A closing delimiter just past the spelling window still parses normally.
    Check(Prefix + "*" + Head + "9)*( +17)*(- 17)*(0x11)", 2);
    Check(Prefix + "#8", 2, Prefix.size());
    Check(Prefix + '\0', 2, Prefix.size());
    for (const auto *Tail : {"*(", "*(-", "*(-17"}) {
      const auto Incomplete = Prefix + Tail;
      Check(Incomplete, 2, Incomplete.size());
    }
    const std::string Nested = "x*y*(17)*((17))";
    Check(Nested, 1, Nested.rfind("(17)"));
    Check(Nested, 0);
  }
}

} // namespace

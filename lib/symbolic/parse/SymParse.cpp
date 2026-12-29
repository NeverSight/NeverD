//===- SymParse.cpp - Parsing symbolic expressions ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements the operator grammar and \c parseSymExpr.  Lexing lives in
/// SymParseLex.cpp and the literal and call forms in SymParseCall.cpp;
/// SymPrint.cpp implements the inverse rendering operation.  All four share
/// the precedence ladder in the private SymParseDetail.h header.
///
//===----------------------------------------------------------------------===//

#include "neverd/symbolic/SymParse.h"

#include "../SymWeightedFactor.h"
#include "SymParseDetail.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/SaveAndRestore.h"

#include <optional>

namespace neverd::symbolic::detail {

namespace {

int binaryPrec(llvm::StringRef S) {
  if (S.size() == 1) {
    switch (S.front()) {
    case '|':
      return PrecBitOr;
    case '^':
      return PrecBitXor;
    case '&':
      return PrecBitAnd;
    case '<':
    case '>':
      return PrecRelational;
    case '+':
    case '-':
      return PrecAdditive;
    case '*':
    case '/':
    case '%':
      return PrecMultiplicative;
    default:
      return 0;
    }
  }
  if (S.size() == 2) {
    switch (S.front()) {
    case '|':
      return S.back() == '|' ? PrecLogOr : 0;
    case '&':
      return S.back() == '&' ? PrecLogAnd : 0;
    case '=':
    case '!':
      return S.back() == '=' ? PrecEquality : 0;
    case '<':
    case '>':
      return S.back() == '='         ? PrecRelational
             : S.back() == S.front() ? PrecShift
                                     : 0;
    default:
      return 0;
    }
  }
  return 0;
}

} // namespace

SymParseResult Parser::run() {
  SymParseResult Result;
  SymRef Root = parseExpr();
  if (!Failed && Lex.peek().K != Token::End)
    fail(Lex.peek().Offset,
         "unexpected '" + Lex.peek().Text + "' after the expression");
  if (Failed) {
    Result.Error = std::move(Error);
    Result.ErrorOffset = ErrorOffset;
    return Result;
  }
  Result.Root = Root;
  return Result;
}

SymRef Parser::parseTernary() {
  SymRef C = parseBinary(PrecLogOr);
  if (Failed || !isPunct("?"))
    return C;

  size_t Offset = Lex.peek().Offset;
  Lex.take();
  DepthGuard Guard(*this, Offset);
  if (Failed)
    return {};
  SymRef T = parseTernary();
  if (Failed || !expectPunct(":"))
    return {};
  SymRef E = parseTernary();
  if (Failed)
    return {};
  return makeIte(C, T, E);
}

SymRef Parser::parseBinary(int MinPrec) {
  SymRef L = parseUnary();
  if (Failed)
    return {};

  while (Lex.peek().K == Token::Punct) {
    llvm::StringRef S = Lex.peek().Text;
    int P = binaryPrec(S);
    if (P == 0 || P < MinPrec)
      break;
    Lex.take();
    // Every infix operator here is left-associative, so the right side stops
    // at the next operator of equal strength.
    // A repeated word can start immediately after the coefficient,
    // before a chain has exposed two nonconstant factors. Only the
    // parenthesized operand is eligible, not a prefix of a product.
    SymRef R;
    if (S == "*" && Reuse == CallReuse::OutsideProduct && isPunct("(")) {
      llvm::SaveAndRestore Scope(Reuse, CallReuse::GroupedFactor);
      R = parseBinary(P + 1);
    } else
      R = parseBinary(P + 1);
    if (Failed)
      return {};
    L = applyBinary(S, L, R);
    if (Failed)
      return {};

    // Once a product has two nonconstant factors, a longer multiplication
    // chain cannot expose the builder's single-shift/coefficient fold. Collect
    // the rest at this width instead of interning every growing prefix. Other
    // operators and width changes still finish the exact left-associated word.
    if (S == "*" && Ctx.op(L) == SymOp::Mul &&
        Ctx.numOperands(L) - unsigned(Ctx.isConst(Ctx.operand(L, 0))) >= 2 &&
        isPunct("*")) {
      auto Mode = Reuse;
      if (Mode == CallReuse::OutsideProduct) {
        // Reuse complete multi-term sums with independent field calls.
        const auto First = Ctx.operands(L).back();
        const auto Factor = readWeightedFactor(Ctx, First);
        const bool Sum = Ctx.op(First) == SymOp::Add
                             ? Ctx.numOperands(First) > 2 || Factor.Outer.Mask
                             : bool(Factor.Offset);
        // Repeated selectors wrap the same word in different products.
        // Keep arithmetic progressions on the cheaper coefficient path.
        const bool Word = isBitwise(Ctx.op(First)) &&
                          llvm::all_of(Ctx.operands(First), [&](SymRef V) {
                            return Ctx.isVar(V) || isBitwise(Ctx.op(V));
                          });
        Mode = Sum || Word ? CallReuse::GroupedFactor : CallReuse::Factor;
      }
      llvm::SaveAndRestore Scope(Reuse, Mode);
      llvm::SmallVector<SymRef, 16> Factors{L};
      while (consumePunct("*")) {
        R = parseBinary(P + 1);
        if (Failed)
          return {};
        if (Ctx.width(R) != Ctx.width(L)) {
          L = applyBinary("*", Ctx.mkMul(Factors), R);
          Factors.clear();
          break;
        }
        Factors.push_back(R);
      }
      if (!Factors.empty())
        L = Ctx.mkMul(Factors);
    }
  }
  return L;
}

SymRef Parser::applyBinary(llvm::StringRef S, SymRef A, SymRef B) {
  // The short-circuit forms are the only ones that read their operands as
  // conditions rather than as words.
  if (S == "&&")
    return Ctx.mkAnd(toBool(A), toBool(B));
  if (S == "||")
    return Ctx.mkOr(toBool(A), toBool(B));

  unify(A, B);
  if (S.size() == 1) {
    switch (S.front()) {
    case '|':
      return Ctx.mkOr(A, B);
    case '^':
      return Ctx.mkXor(A, B);
    case '&':
      return Ctx.mkAnd(A, B);
    case '<':
      return Ctx.mkUlt(A, B);
    case '>':
      return Ctx.mkUgt(A, B);
    case '+':
      return Ctx.mkAdd(A, B);
    case '-':
      return Ctx.mkSub(A, B);
    case '*':
      return Ctx.mkMul(A, B);
    case '/':
      return Ctx.mkUDiv(A, B);
    case '%':
      return Ctx.mkURem(A, B);
    default:
      llvm_unreachable("binaryPrec accepted an unknown single-byte operator");
    }
  }
  if (S == "==")
    return Ctx.mkEq(A, B);
  if (S == "!=")
    return Ctx.mkNe(A, B);
  if (S == "<=")
    return Ctx.mkUle(A, B);
  if (S == ">=")
    return Ctx.mkUge(A, B);
  if (S == "<<")
    return Ctx.mkShl(A, B);
  if (S == ">>")
    return Ctx.mkLShr(A, B);
  llvm_unreachable("binaryPrec accepted an operator applyBinary does not know");
}

SymRef Parser::parseUnary() {
  const Token &T = Lex.peek();
  if (T.K == Token::Punct &&
      (T.Text == "~" || T.Text == "-" || T.Text == "!" || T.Text == "+")) {
    llvm::StringRef S = T.Text;
    size_t Offset = T.Offset;
    Lex.take();
    DepthGuard Guard(*this, Offset);
    if (Failed)
      return {};
    if (Width > 64 && S == "-" && Lex.peek().K == Token::Number)
      return makeLiteral(Lex.take(), /*Negative=*/true);
    SymRef A = parseUnary();
    if (Failed)
      return {};
    if (S == "+")
      return A;
    if (S == "-")
      return Ctx.mkNeg(A);
    if (S == "~")
      return Ctx.mkNot(A);
    // `!` is logical, so at any width above one it asks whether the value is
    // zero rather than complementing its bits.
    uint32_t W = Ctx.width(A);
    return W == 1 ? Ctx.mkNot(A) : Ctx.mkEq(A, Ctx.mkZero(W));
  }
  return parsePrimary();
}

SymRef Parser::parseGroup(size_t Offset) {
  Lex.take();
  DepthGuard Guard(*this, Offset);
  if (Failed)
    return {};
  SymRef E = parseExpr();
  if (Failed || !expectPunct(")"))
    return {};
  return E;
}

SymRef Parser::parsePrimary() {
  const Token &T = Lex.peek();
  switch (T.K) {
  case Token::End:
    fail(T.Offset, "expected an expression");
    return {};

  case Token::Number:
    return makeLiteral(Lex.take());

  case Token::Ident: {
    Token Id = Lex.take();
    if (isPunct("("))
      return parseCall(Id);

    uint32_t W = parseWidthSuffix(Width);
    if (Failed)
      return {};
    // Keep a name-only declaration width-stable for readable parsed formulas.
    // Width-specific and structured identities can coexist internally, but a
    // textual name with one unambiguous declaration must not silently change
    // meaning across occurrences.
    if (const auto Existing = Ctx.findVarRef(Id.Text)) {
      const uint32_t Have = Ctx.width(Existing);
      if (Have != W) {
        fail(Id.Offset, "'" + Id.Text + "' was already declared at width " +
                            llvm::Twine(Have));
        return {};
      }
      return Existing;
    }
    if (Ctx.hasVarName(Id.Text)) {
      fail(Id.Offset,
           "'" + Id.Text + "' names more than one symbolic variable");
      return {};
    }
    return Ctx.mkVar(Id.Text, W);
  }

  case Token::Punct: {
    if (T.Text == "(") {
      size_t Offset = T.Offset;
      switch (Reuse) {
      case CallReuse::Disabled:
      case CallReuse::OutsideProduct:
        return parseGroup(Offset);
      case CallReuse::Factor:
      case CallReuse::InsideGroup: {
        const auto Spelling = Reuse == CallReuse::Factor
                                  ? Lex.coefficientSpelling(Offset)
                                  : Lex.simpleSpelling(Offset);
        if (Spelling.empty())
          return parseGroup(Offset);
        return reuseSpelling(Spelling, [&] { return parseGroup(Offset); });
      }
      case CallReuse::GroupedFactor:
      case CallReuse::InsideCall: {
        const auto Inner = Reuse == CallReuse::GroupedFactor
                               ? CallReuse::Factor
                               : CallReuse::InsideGroup;
        llvm::SaveAndRestore Scope(Reuse, Inner);
        return reuseProductTerm(Offset, [&] { return parseGroup(Offset); });
      }
      }
      llvm_unreachable("unknown parser reuse mode");
    }
    fail(T.Offset, "unexpected '" + T.Text + "'");
    return {};
  }
  }
  llvm_unreachable("unhandled token kind");
}

} // namespace neverd::symbolic::detail

namespace neverd::symbolic {

SymParseResult parseSymExpr(SymContext &Ctx, llvm::StringRef Text,
                            uint32_t Width) {
  return parseSymExpr(Ctx, Text, Width, SymParseOptions{});
}

SymParseResult parseSymExpr(SymContext &Ctx, llvm::StringRef Text,
                            uint32_t Width, const SymParseOptions &Options) {
  return detail::Parser(Ctx, Text, Width, Options).run();
}

} // namespace neverd::symbolic

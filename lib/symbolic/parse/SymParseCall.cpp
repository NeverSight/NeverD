//===- SymParseCall.cpp - Literals and call forms of the syntax -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements the leaf and call halves of the grammar: numeric literals, the
/// `#<bits>` width suffix, and the named forms that stand in for operators
/// with no C spelling — the signed and rotating ones, and everything that
/// changes width.
///
//===----------------------------------------------------------------------===//

#include "SymParseDetail.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/SaveAndRestore.h"

#include <algorithm>
#include <cstring>

namespace neverd::symbolic::detail {

namespace {

/// True for the forms whose trailing arguments are bit positions rather than
/// expressions.  They are parsed as plain integers because a bit count is not
/// a value in the expression's word size — `zext(x, 256)` has to mean 256 even
/// when the surrounding width is 8.
bool takesBitCounts(llvm::StringRef F) {
  return F == "zext" || F == "sext" || F == "trunc" || F == "extract";
}

// Convert eight lexer-validated ASCII digits. In each byte, bit 6 is set
// for A-F and a-f, whose low four bits are nine below the digit value.
uint32_t readEightHexDigits(const char *Digits) {
  const uint64_t Bytes = llvm::support::endian::read64be(Digits);
  const uint64_t Letters = (Bytes >> 6) & UINT64_C(0x0101010101010101);
  const uint64_t Nibbles = (Bytes & UINT64_C(0x0f0f0f0f0f0f0f0f)) + 9 * Letters;
  // Pack pairs of nibbles, then pairs of bytes and finally two halfwords.
  const uint64_t Pairs =
      (Nibbles | (Nibbles >> 4)) & UINT64_C(0x00ff00ff00ff00ff);
  const uint64_t Quads = (Pairs | (Pairs >> 8)) & UINT64_C(0x0000ffff0000ffff);
  return static_cast<uint32_t>(Quads | (Quads >> 16));
}

uint64_t readHexWord(const char *Digits) {
  return (uint64_t(readEightHexDigits(Digits)) << 32) |
         readEightHexDigits(Digits + 8);
}

// The lexer has validated these digits. Reduce adjacent digits to
// pairs and then quads. Neither sum can carry into the next byte or
// halfword: the maximum values are 99 and 9999 respectively.
uint32_t readEightDecimalDigits(const char *Digits) {
  const uint64_t V =
      llvm::support::endian::read64be(Digits) & UINT64_C(0x0f0f0f0f0f0f0f0f);
  const uint64_t Pairs = (10 * (V >> 8) + V) & UINT64_C(0x00ff00ff00ff00ff);
  const uint64_t Quads =
      (100 * (Pairs >> 16) + Pairs) & UINT64_C(0x0000ffff0000ffff);
  return uint32_t(Quads >> 32) * 10000 + uint32_t(Quads);
}

SymRef literalValue(SymContext &Ctx, const Token &N, uint32_t W) {
  if (N.Radix == 10) {
    // The lexer already established every digit. A group of up to 19
    // decimal digits fits a limb. Longer literals denote a residue at W,
    // including when a #width suffix narrows a much larger number.
    constexpr size_t ChunkDigits = 19;
    constexpr uint64_t ChunkRadix = 10000000000000000000ULL;
    // Each omitted decimal place carries a factor 10^W, divisible by 2^W.
    auto Digits = N.Digits.take_back(W);
    auto Take = [&](size_t Count) {
      uint64_t Chunk = 0;
      while (Count >= 8) {
        Chunk = Chunk * 100000000 + readEightDecimalDigits(Digits.data());
        Digits = Digits.drop_front(8);
        Count -= 8;
      }
      for (char Digit : Digits.take_front(Count))
        Chunk = Chunk * 10 + (Digit - '0');
      Digits = Digits.drop_front(Count);
      return Chunk;
    };
    if (Digits.size() <= ChunkDigits)
      return Ctx.mkConst(W, Take(Digits.size()));
    uint64_t First = Take(1 + (Digits.size() - 1) % ChunkDigits);
    if (W <= 64) {
      while (!Digits.empty())
        First = First * ChunkRadix + Take(ChunkDigits);
      return Ctx.mkConst(W, First);
    }
    // Each radix step grows the accumulator by at most one limb.
    // Fuse the multiply and add, retaining only limbs that can reach W.
    // APInt discards any unused bits of the final limb.
    const unsigned Limit = llvm::APInt::getNumWords(W);
    llvm::SmallVector<uint64_t, 8> Words;
    Words.resize_for_overwrite(
        std::min<size_t>(Limit, 1 + Digits.size() / ChunkDigits));
    Words.front() = First;
    unsigned Used = 1;
    while (!Digits.empty()) {
      const unsigned Next = std::min(Used + 1, Limit);
      llvm::APInt::tcMultiplyPart(Words.data(), Words.data(), ChunkRadix,
                                  Take(ChunkDigits), Used, Next, false);
      Used = Next;
    }
    return Ctx.mkConst(llvm::APInt(W, Words));
  }

  // Binary and hexadecimal digits occupy fixed bit positions. The lexer has
  // validated the whole token, including any high digits discarded at W.
  const unsigned DigitBits = N.Radix == 16 ? 4 : 1;
  const unsigned PerWord = 64 / DigitBits;
  auto Digits = N.Digits.take_back(1 + (W - 1) / DigitBits);
  auto ReadWord = [&](llvm::StringRef Tail) {
    if (DigitBits == 4 && Tail.size() == 16)
      return readHexWord(Tail.data());
    uint64_t Word = 0;
    for (char D : Tail)
      Word = (Word << DigitBits) | llvm::hexDigitValue(D);
    return Word;
  };
  if (Digits.size() <= PerWord)
    return Ctx.mkConst(W, ReadWord(Digits));

  llvm::SmallVector<uint64_t, 8> Words;
  Words.resize_for_overwrite(1 + (Digits.size() - 1) / PerWord);
  // Wide masks and scales often repeat entire limbs. Compare only
  // complete, validated hex blocks; the leading fragment has no padding.
  const size_t Full = DigitBits == 4 ? Digits.size() / 16 : 0;
  for (size_t I = 0; I < Full; ++I) {
    const char *P = Digits.end() - 16 * (I + 1);
    Words[I] =
        I && std::memcmp(P, P + 16, 16) == 0 ? Words[I - 1] : readHexWord(P);
  }
  Digits = Digits.drop_back(16 * Full);
  for (size_t I = Full; I < Words.size(); ++I) {
    const auto Tail = Digits.take_back(PerWord);
    Words[I] = ReadWord(Tail);
    Digits = Digits.drop_back(Tail.size());
  }
  return Ctx.mkConst(llvm::APInt(W, Words));
}

} // namespace

SymRef Parser::makeLiteral(const Token &N, bool Negative) {
  if (N.Digits.empty()) {
    fail(N.Offset, "malformed numeric literal");
    return {};
  }
  uint32_t W = parseWidthSuffix(Width);
  if (Failed)
    return {};

  if (W == Width && W > 64) {
    auto &[Value, Negated] = WideLiterals[{N.Digits, N.Radix}];
    if (!Value)
      Value = literalValue(Ctx, N, W);
    if (Negative && !Negated)
      Negated = Ctx.mkNeg(Value);
    return Negative ? Negated : Value;
  }
  const auto Value = literalValue(Ctx, N, W);
  return Negative ? Ctx.mkNeg(Value) : Value;
}

uint32_t Parser::parseWidthSuffix(uint32_t Default) {
  if (!isPunct("#"))
    return Default;
  size_t Offset = Lex.peek().Offset;
  Lex.take();
  uint64_t W = 0;
  if (!parsePlainInt(W))
    return Default;
  if (!validateWidth(W, Offset)) {
    return Default;
  }
  return static_cast<uint32_t>(W);
}

bool Parser::parsePlainInt(uint64_t &Out) {
  const Token &T = Lex.peek();
  if (T.K != Token::Number || T.Digits.empty()) {
    fail(T.Offset, "expected a bit count");
    return false;
  }
  Token N = Lex.take();
  // Up to nineteen validated decimal digits fit a 64-bit bit count.
  if (N.Radix == 10 && N.Digits.size() <= 19) {
    Out = 0;
    for (char C : N.Digits)
      Out = Out * 10 + (C - '0');
    return true;
  }
  if (N.Digits.getAsInteger(N.Radix, Out)) {
    fail(N.Offset, "bit count is out of range");
    return false;
  }
  return true;
}

SymRef Parser::parseCall(const Token &Name) {
  DepthGuard Guard(*this, Name.Offset);
  if (Failed)
    return {};
  if ((Reuse != CallReuse::Factor && Reuse != CallReuse::GroupedFactor) ||
      Name.Text == "concat")
    return parseCallArguments(Name);
  // Read the two field calls inside a concatenation independently. Each
  // outer call and its disjoint parenthesized operands are scanned once.
  llvm::SaveAndRestore Scope(Reuse, CallReuse::InsideCall);
  return reuseProductTerm(Name.Offset,
                          [&] { return parseCallArguments(Name); });
}

SymRef Parser::parseCallArguments(const Token &Name) {
  Lex.take(); // opening parenthesis

  if (Name.Text == "varid") {
    const size_t IdOffset = Lex.peek().Offset;
    uint64_t Id = 0;
    if (!parsePlainInt(Id) || !expectPunct(")"))
      return {};
    if (Id >= Ctx.numVars()) {
      fail(IdOffset, "symbolic variable id is out of range");
      return {};
    }
    const uint32_t Width = Ctx.varInfo(static_cast<uint32_t>(Id)).Width;
    if (!validateWidth(Width, IdOffset))
      return {};
    return Ctx.varRef(static_cast<uint32_t>(Id));
  }
  return takesBitCounts(Name.Text) ? parseWidthCall(Name)
                                   : parseVariadicCall(Name);
}

SymRef Parser::parseWidthCall(const Token &Name) {
  llvm::StringRef F = Name.Text;
  SymRef A = parseExpr();
  if (Failed)
    return {};

  unsigned NumCounts = F == "extract" ? 2 : 1;
  uint64_t Counts[2] = {0, 0};
  size_t Offsets[2] = {0, 0};
  for (unsigned I = 0; I < NumCounts; ++I) {
    if (!expectPunct(","))
      return {};
    Offsets[I] = Lex.peek().Offset;
    if (!parsePlainInt(Counts[I]))
      return {};
  }
  if (!expectPunct(")"))
    return {};

  uint32_t AW = Ctx.width(A);
  if (F == "extract") {
    uint64_t Low = Counts[0], W = Counts[1];
    if (!validateWidth(W, Offsets[1]))
      return {};
    if (Low > AW || W > uint64_t(AW) - Low) {
      fail(Offsets[0], "extract window does not fit in a " + llvm::Twine(AW) +
                           "-bit operand");
      return {};
    }
    return Ctx.mkExtract(A, static_cast<uint32_t>(Low),
                         static_cast<uint32_t>(W));
  }

  uint64_t W = Counts[0];
  if (!validateWidth(W, Offsets[0])) {
    return {};
  }
  if (F == "trunc") {
    if (W > AW) {
      fail(Offsets[0],
           "trunc must not widen a " + llvm::Twine(AW) + "-bit operand");
      return {};
    }
    return Ctx.mkExtract(A, 0, static_cast<uint32_t>(W));
  }
  if (W < AW) {
    fail(Offsets[0],
         F + " must not narrow a " + llvm::Twine(AW) + "-bit operand");
    return {};
  }
  return F == "zext" ? Ctx.mkZExt(A, static_cast<uint32_t>(W))
                     : Ctx.mkSExt(A, static_cast<uint32_t>(W));
}

SymRef Parser::parseVariadicCall(const Token &Name) {
  llvm::SmallVector<SymRef, 4> Args;
  if (!isPunct(")")) {
    do {
      SymRef A = parseExpr();
      if (Failed)
        return {};
      Args.push_back(A);
    } while (consumePunct(","));
  }
  if (!expectPunct(")"))
    return {};
  return applyVariadic(Name, Args);
}

void Parser::unifyAll(llvm::MutableArrayRef<SymRef> Args) {
  uint32_t W = 0;
  for (SymRef A : Args)
    W = std::max(W, Ctx.width(A));
  for (SymRef &A : Args)
    if (Ctx.width(A) != W)
      A = Ctx.mkZExt(A, W);
}

SymRef Parser::applyVariadic(const Token &Name,
                             llvm::MutableArrayRef<SymRef> Args) {
  llvm::StringRef F = Name.Text;
  size_t N = Args.size();

  auto arity = [&](size_t Want) {
    if (N == Want)
      return true;
    fail(Name.Offset, F + " takes " + llvm::Twine(Want) + " argument" +
                          (Want == 1 ? "" : "s") + ", got " + llvm::Twine(N));
    return false;
  };

  if (F == "add" || F == "mul" || F == "and" || F == "or" || F == "xor" ||
      F == "concat") {
    if (N == 0) {
      fail(Name.Offset, F + " needs at least one argument");
      return {};
    }
    // Concatenation is the one variadic that means to keep its operands at
    // different widths.
    if (F == "concat")
      return Ctx.mkConcat(Args);
    unifyAll(Args);
    if (F == "add")
      return Ctx.mkAdd(Args);
    if (F == "mul")
      return Ctx.mkMul(Args);
    if (F == "and")
      return Ctx.mkAnd(Args);
    if (F == "or")
      return Ctx.mkOr(Args);
    return Ctx.mkXor(Args);
  }

  if (F == "not" || F == "neg") {
    if (!arity(1))
      return {};
    return F == "not" ? Ctx.mkNot(Args[0]) : Ctx.mkNeg(Args[0]);
  }

  if (F == "ite") {
    if (!arity(3))
      return {};
    return makeIte(Args[0], Args[1], Args[2]);
  }

  if (F == "sub" || F == "udiv" || F == "sdiv" || F == "urem" || F == "srem" ||
      F == "shl" || F == "lshr" || F == "ashr" || F == "rol" || F == "ror" ||
      F == "eq" || F == "ne" || F == "ult" || F == "ule" || F == "ugt" ||
      F == "uge" || F == "slt" || F == "sle" || F == "sgt" || F == "sge") {
    if (!arity(2))
      return {};
    SymRef A = Args[0], B = Args[1];
    unify(A, B);
    if (F == "sub")
      return Ctx.mkSub(A, B);
    if (F == "udiv")
      return Ctx.mkUDiv(A, B);
    if (F == "sdiv")
      return Ctx.mkSDiv(A, B);
    if (F == "urem")
      return Ctx.mkURem(A, B);
    if (F == "srem")
      return Ctx.mkSRem(A, B);
    if (F == "shl")
      return Ctx.mkShl(A, B);
    if (F == "lshr")
      return Ctx.mkLShr(A, B);
    if (F == "ashr")
      return Ctx.mkAShr(A, B);
    if (F == "rol")
      return Ctx.mkRol(A, B);
    if (F == "ror")
      return Ctx.mkRor(A, B);
    if (F == "eq")
      return Ctx.mkEq(A, B);
    if (F == "ne")
      return Ctx.mkNe(A, B);
    if (F == "ult")
      return Ctx.mkUlt(A, B);
    if (F == "ule")
      return Ctx.mkUle(A, B);
    if (F == "ugt")
      return Ctx.mkUgt(A, B);
    if (F == "uge")
      return Ctx.mkUge(A, B);
    if (F == "slt")
      return Ctx.mkSlt(A, B);
    if (F == "sle")
      return Ctx.mkSle(A, B);
    if (F == "sgt")
      return Ctx.mkSgt(A, B);
    return Ctx.mkSge(A, B);
  }

  fail(Name.Offset, "unknown function '" + F + "'");
  return {};
}

} // namespace neverd::symbolic::detail

//===- SymParseLex.cpp - Lexing symbolic expression text ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements the lexer declared in SymParseDetail.h: the scan from input text
/// to the identifier, number and punctuator tokens the grammar in SymParse.cpp
/// consumes.
///
//===----------------------------------------------------------------------===//

#include "SymParseDetail.h"

#include "neverd/symbolic/Limits.h"

#include <algorithm>
#include <cctype>
#include <cstdint>

namespace neverd::symbolic::detail {

namespace {

bool isDigit(char C) { return C >= '0' && C <= '9'; }

bool isHexDigit(uint8_t C) {
  // Keep both differences in byte lanes. Relative to 'A', the two
  // letter ranges start at 0 and 32. Clear only the case bit so a
  // non-ASCII byte cannot alias either range.
  const uint8_t Digit = C - '0';
  const uint8_t Letter = (C - 'A') & 0xdf;
  return (Digit < 10) | (Letter < 6);
}

bool isRadixDigit(char C, unsigned Radix) {
  switch (Radix) {
  case 16:
    return isHexDigit(static_cast<unsigned char>(C));
  case 2:
    return C == '0' || C == '1';
  default:
    return isDigit(C);
  }
}

} // namespace

llvm::StringRef Lexer::parenthesizedSpelling(size_t Begin, size_t Limit) const {
  size_t Open = 1;
  const size_t End = Begin + std::min(Text.size() - Begin, Limit);
  for (size_t I = Pos; I < End; ++I) {
    if (Text[I] == '(')
      ++Open;
    else if (Text[I] == ')' && !--Open)
      return Text.slice(Begin, I + 1);
  }
  return {};
}

void Lexer::advance() {
  while (Pos < Text.size()) {
    const unsigned char Byte = Text[Pos];
    if (Byte == ' ') {
      ++Pos;
      continue;
    }
    // Printable ASCII tokens never require a locale lookup.
    if ((Byte > ' ' && Byte < 128) || !std::isspace(Byte))
      break;
    ++Pos;
  }

  Cur = Token{};
  Cur.Offset = Pos;
  if (Pos >= Text.size())
    return;

  char C = Text[Pos];

  if (isIdentStart(C)) {
    size_t Start = Pos;
    while (Pos < Text.size() && isIdentBody(Text[Pos]))
      ++Pos;
    Cur.K = Token::Ident;
    Cur.Text = Text.slice(Start, Pos);
    return;
  }

  if (isDigit(C)) {
    unsigned Radix = 10;
    if (C == '0' && Pos + 1 < Text.size()) {
      char P = Text[Pos + 1];
      if (P == 'x' || P == 'X')
        Radix = 16;
      else if (P == 'b' || P == 'B')
        Radix = 2;
      if (Radix != 10)
        Pos += 2;
    }
    size_t Start = Pos;
    // Scan complete blocks of a wide literal. On a partial or invalid
    // block the scalar tail locates the exact token boundary.
    auto ScanBlocks = [&](auto ValidDigit) {
      constexpr size_t Block = 16;
      while (Text.size() - Pos >= Block) {
        bool Valid = true;
        for (size_t I = 0; I < Block; ++I)
          Valid &= ValidDigit(Text[Pos + I]);
        if (!Valid)
          break;
        Pos += Block;
      }
    };
    if (Radix == 16)
      ScanBlocks(isHexDigit);
    else if (Radix == 10)
      ScanBlocks(isDigit);
    while (Pos < Text.size() && isRadixDigit(Text[Pos], Radix))
      ++Pos;
    Cur.K = Token::Number;
    Cur.Digits = Text.slice(Start, Pos);
    Cur.Radix = Radix;
    return;
  }

  // Only these prefixes have a two-character spelling. Dispatch once instead
  // of repeatedly measuring and comparing every punctuator at every token.
  // Taking the pair first preserves maximal munch; all other bytes retain the
  // one-character fallback, including invalid punctuation and embedded NULs.
  size_t Length = 1;
  if (Pos + 1 < Text.size()) {
    const char Next = Text[Pos + 1];
    switch (C) {
    case '<':
    case '>':
      Length += Next == C || Next == '=';
      break;
    case '=':
    case '!':
      Length += Next == '=';
      break;
    case '&':
    case '|':
      Length += Next == C;
      break;
    default:
      break;
    }
  }
  Cur.K = Token::Punct;
  Cur.Text = Text.slice(Pos, Pos + Length);
  Pos += Length;
}

} // namespace neverd::symbolic::detail

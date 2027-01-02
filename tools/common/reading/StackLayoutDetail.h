//===- StackLayoutDetail.h - Shared stack reading grammar -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Internal declarations of the two C writers and references in their
/// original UTF-8 coordinates. A projection never owns the source text.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_READING_STACKLAYOUTDETAIL_H
#define NEVERD_TOOLS_COMMON_READING_STACKLAYOUTDETAIL_H

#include "StackLayout.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::reading::stack {
using Text = std::string_view;

bool take(Text &S, Text Prefix);
bool letter(char C);
bool word(char C);
Text leftTrim(Text S);
unsigned scalarBytes(Text Type);
bool simpleUse(Text Before, Text After);

struct Token {
  size_t Begin, End;
  Text text(Text S) const { return S.substr(Begin, End - Begin); }
};

// Scan a unit once, not once per possible frame. Strings, comments and
// initializers in the prelude must not create names or close a function.
class Tokens {
  Text Source;
  size_t Pos = 0;

public:
  explicit Tokens(Text S) : Source(S) {}
  bool next(Token &T, bool Expressions = false) {
    while (Pos < Source.size()) {
      const size_t Begin = Pos;
      const Text Rest = Source.substr(Pos);
      const char C = Source[Pos++];
      if (Rest.starts_with("//")) {
        const auto End = Source.find('\n', Pos);
        Pos = End == Text::npos ? Source.size() : End;
        continue;
      }
      if (Rest.starts_with("/*")) {
        const auto End = Source.find("*/", Pos + 1);
        if (End == Text::npos)
          return false;
        Pos = End + 2;
        continue;
      }
      if (C == '"' || C == '\'' || C == '`') {
        if (C == '"' && Begin && Source[Begin - 1] == 'R') {
          // C++ raw string, including encoding prefixes.
          const auto Open = Source.find('(', Pos);
          if (Open == Text::npos || Open - Pos > 16)
            return false;
          const auto End = Source.find(
              ")" + std::string(Source.substr(Pos, Open - Pos)) + "\"",
              Open + 1);
          if (End == Text::npos)
            return false;
          Pos = End + Open - Pos + 2;
          continue;
        }
        while (Pos < Source.size() && Source[Pos] != C) {
          if (C != '`' && Source[Pos] == '\\')
            ++Pos;
          ++Pos;
        }
        if (Pos >= Source.size())
          return false;
        ++Pos;
        continue;
      }
      if (word(C)) {
        while (Pos < Source.size() && word(Source[Pos]))
          ++Pos;
        if (!letter(C))
          continue;
      } else if (Expressions && Rest.starts_with("->")) {
        ++Pos;
      } else if (C != '{' && C != '}' && C != ';' &&
                 !(Expressions &&
                   (C == '(' || C == ')' || C == ',' || C == '.'))) {
        continue;
      }
      T = {Begin, Pos};
      return true;
    }
    return false;
  }
  bool complete() const { return Pos == Source.size(); }
};

struct Scope {
  size_t Header = 0, Close = 0;
  bool Record = false;
  std::vector<Token> Names;
  std::set<Text> RecordTypes;
  std::set<Text> DefinedRecords;
  bool Lifetimes = false;

  // Observe the emitter's forward typedefs once per translation unit. An
  // arbitrary identifier in a type position might be a macro hiding a star.
  void endDeclaration(Text Source) {
    if (Names.size() >= 4) {
      const auto Tail = std::span(Names).last(4);
      const auto Kind = Tail[1].text(Source);
      if (Tail[0].text(Source) == "typedef" &&
          (Kind == "struct" || Kind == "union") &&
          Tail[2].text(Source) == Tail[3].text(Source))
        RecordTypes.insert(Tail[3].text(Source));
    }
    Names.clear();
  }
};

struct Lines {
  Text Source;
  std::vector<size_t> Starts;
  explicit Lines(Text S) : Source(S), Starts{0} {
    for (size_t I = S.find('\n'); I != Text::npos; I = S.find('\n', I + 1))
      Starts.push_back(I + 1);
  }
  size_t row(size_t At) const {
    return std::upper_bound(Starts.begin(), Starts.end(), At) - Starts.begin() -
           1;
  }
  Text operator[](size_t Row) const {
    const size_t End =
        Row + 1 < Starts.size() ? Starts[Row + 1] - 1 : Source.size();
    return Source.substr(Starts[Row], End - Starts[Row]);
  }
};

struct Field {
  Text Name;
  Text Type; // Only for scalar integers.
  size_t Row;
  uint64_t Offset = 0;
  unsigned Bytes = 0; // A scalar or raw byte run usable by the view rules.
  unsigned Elements = 0, ElementBytes = 0; // Other fixed-width integer arrays.
  bool Array = false;
  bool Gap = false;
};

// The full C emitter addresses a region as ((char*)&frameN + bytes).
// Preserve both sides of that expression: a load has a width; an argument
// has only the bounds and alignment established for its actual consumer.
struct FrameAddress {
  const Field *Member;
  Text Before, After;
  unsigned Offset;
};

// References from the same token walk used for the ordinary record. Keep
// the identifier out of the replacement when removing its qualifier.
struct RecordUse {
  size_t Field, Row, Edit;
  size_t Begin, Member, End; // Member is zero for a byte offset from the base.
  size_t ZeroEnd = 0; // Exclusive field index, zero if not a proved fill.
  const StackProof::Zero *Nested = nullptr;
};

Text plainMemberType(const Field &F, Text Decl, const Scope &Body);
std::optional<FrameAddress> frameAddress(Text Line, size_t Root, Text Storage,
                                         std::span<const Field> Fields);
void byteAddresses(const Lines &Code, const Scope &Body, StackLayout &Frame);
void expandZero(const Lines &Code, const RecordUse &Use,
                std::span<const Field> Fields, size_t Indent,
                StackLayout &Frame);

/// An additional proof path, never a relaxation of ordinary object or
/// whole-buffer checks. Use the original fields for the ordinary fallback.
bool hasLifetimes(const StackProof &Proof);
std::vector<Field> lifetimeLayout(const Lines &Code, const Scope &Body,
                                  const StackProof &Proof,
                                  const std::vector<Field> &Fields);
std::optional<StackLayout> lifetimeLocals(const Lines &Code, const Scope &Body,
                                          const StackProof &Proof,
                                          std::span<const Field> Fields,
                                          std::span<const RecordUse> Uses,
                                          size_t Indent, StackLayout Frame);

} // namespace neverd::reading::stack

#endif // NEVERD_TOOLS_COMMON_READING_STACKLAYOUTDETAIL_H

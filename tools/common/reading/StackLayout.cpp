//===- StackLayout.cpp - Compact C stack declarations and uses ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recognize only the declarations the two C writers emit. A record stays
/// intact until every use in its function is understood. Build edits in
/// original coordinates, so navigation and the command line agree.
//===----------------------------------------------------------------------===//

#include "StackLayout.h"

#include "ResourceLimits.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <set>
#include <span>
#include <utility>

namespace neverd::reading {
namespace {
using Text = std::string_view;

bool take(Text &S, Text Prefix) {
  if (!S.starts_with(Prefix))
    return false;
  S.remove_prefix(Prefix.size());
  return true;
}

bool digit(char C) { return C >= '0' && C <= '9'; }
bool letter(char C) {
  return C == '_' || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z');
}
bool word(char C) {
  // A UTF-8 identifier cannot expose a generated name in its middle.
  return letter(C) || digit(C) || static_cast<unsigned char>(C) >= 0x80;
}

Text leftTrim(Text S) {
  while (!S.empty() && (S.front() == ' ' || S.front() == '\t'))
    S.remove_prefix(1);
  return S;
}

unsigned number(Text S) {
  if (S.empty() || S.front() == '0')
    return 0;
  unsigned N = 0;
  const char *End = S.data() + S.size();
  auto [Last, EC] = std::from_chars(S.data(), End, N);
  return EC == std::errc{} && Last == End ? N : 0;
}

bool generatedName(Text Name, Text Prefix) {
  if (!take(Name, Prefix))
    return false;
  while (Name.ends_with('_'))
    Name.remove_suffix(1);
  return !Name.empty() &&
         Name.find_first_not_of("0123456789abcdefABCDEF") == Text::npos;
}

bool storageName(Text Name) {
  return Name == "stack_storage" ||
         (take(Name, "frame") && !Name.empty() &&
          Name.find_first_not_of("0123456789") == Text::npos);
}

unsigned scalarBytes(Text Type) {
  take(Type, "u");
  if (!take(Type, "int") || !Type.ends_with("_t"))
    return 0;
  const unsigned Bits = number(Type.substr(0, Type.size() - 2));
  return Bits >= 8 && Bits <= 64 && std::has_single_bit(Bits) ? Bits / 8 : 0;
}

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

// A read must be the complete RHS, a write the complete LHS. In
// particular, &a[i] can expose more than a byte to its consumer.
bool simpleUse(Text Before, Text After) {
  Before = leftTrim(Before);
  if (Before.empty())
    return After.starts_with(" = ") && After.size() > 4 && After.ends_with(';');
  if (After != ";")
    return false;
  if (Before == "return ")
    return true;
  return letter(Before.front()) && Before.ends_with(" = ") &&
         std::all_of(Before.begin(), Before.end() - 3, word);
}

struct Alignment {
  Text Spelling;
  unsigned Bytes = 0;
  std::string with(Text Value) const {
    return std::string(Spelling.substr(0, Spelling.find('('))) + "(" +
           std::string(Value) + ") ";
  }
};

Alignment readAlignment(Text &S) {
  Text Rest = S;
  if (!take(Rest, "_Alignas(") && !take(Rest, "alignas("))
    return {};
  const auto End = Rest.find(") ");
  if (End == Text::npos)
    return {};
  const unsigned N = number(Rest.substr(0, End));
  if (!std::has_single_bit(N))
    return {};
  Rest.remove_prefix(End + 2);
  const Text Prefix = S.substr(0, S.size() - Rest.size());
  S = Rest;
  return {Prefix, N};
}

std::optional<StackLayout> byteArray(const Lines &Code, const Scope &Body) {
  const auto Row = Code.row(Body.Close);
  const Text Line = Code[Row];
  Text Rest = leftTrim(Line);
  const size_t Start = Code.Starts[Row] + Line.size() - Rest.size();
  const auto Align = readAlignment(Rest);
  if (Start == Code.Starts[Row] || !Align.Bytes || !take(Rest, "uint8_t "))
    return std::nullopt;
  const size_t Bracket = Rest.find('[');
  if (Bracket == Text::npos || !Rest.ends_with("];") ||
      !number(Rest.substr(Bracket + 1, Rest.size() - Bracket - 3)))
    return std::nullopt;
  StackLayout Frame;
  Frame.Header = Body.Header;
  Frame.Storage = Rest.substr(0, Bracket);
  Frame.KeepStorage = true;
  bool OnlyBytes = true;
  for (const auto &Name : Body.Names) {
    const Text Word = Name.text(Code.Source);
    if (Word == "frame")
      return std::nullopt;
    if (Word != Frame.Storage)
      continue;
    if ((Frame.Edits.empty() && Name.Begin != Body.Close) ||
        Code.Source.substr(0, Name.Begin).ends_with('.') ||
        Code.Source.substr(0, Name.Begin).ends_with("->") ||
        Code.Source.substr(Name.End).starts_with('.'))
      return std::nullopt;
    if (OnlyBytes && Name.Begin != Body.Close) {
      const size_t I = Code.row(Name.Begin);
      Text After = Code[I].substr(Name.End - Code.Starts[I]);
      OnlyBytes = take(After, "[") && !After.empty() && digit(After.front());
      while (!After.empty() && digit(After.front()))
        After.remove_prefix(1);
      OnlyBytes &=
          take(After, "]") &&
          simpleUse(Code[I].substr(0, Name.Begin - Code.Starts[I]), After);
    }
    Frame.Edits.push_back({Name.Begin, Name.End, "frame"});
  }
  if (Frame.Edits.empty())
    return std::nullopt;
  if (OnlyBytes)
    Frame.Edits.push_back({Start, Start + Align.Spelling.size(), {}});
  return Frame;
}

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

std::optional<Field> readField(Text Line, size_t Row, size_t Indent) {
  Text Decl = leftTrim(Line);
  if (Line.size() - Decl.size() <= Indent || !Decl.ends_with(';'))
    return std::nullopt;
  Decl.remove_suffix(1);
  const auto Left = Decl.find('[');
  const Text Head = Decl.substr(0, Left);
  const auto Space = Head.find_last_of(" *");
  if (Space == Text::npos || Space == 0 || Space + 1 >= Head.size() ||
      !letter(Head.front()) || !letter(Head[Space + 1]) ||
      !std::all_of(Head.begin(), Head.end(), [](char C) {
        return C == ' ' || C == '*' || letter(C) || digit(C);
      }))
    return std::nullopt;
  const Text Name = Head.substr(Space + 1);
  Field F{Name, {}, Row};
  const Text Type = Head.substr(0, Space);
  if (Left == Text::npos) {
    if (Head[Space] == ' ' && (F.Bytes = scalarBytes(Type)))
      F.Type = Type;
    return F;
  }
  F.Array = true;
  Text Tail = Decl.substr(Left);
  while (take(Tail, "[")) {
    const size_t End = Tail.find(']');
    if (End == Text::npos)
      return std::nullopt;
    // A noncanonical bound (e.g. an octal literal) still belongs to
    // the record. Keep it opaque rather than counting it in decimal.
    if (!End || !std::all_of(Tail.begin(), Tail.begin() + End, digit))
      return std::nullopt;
    const unsigned N = number(Tail.substr(0, End));
    Tail.remove_prefix(End + 1);
    if (Tail.empty() && N && Head[Space] == ' ' &&
        Decl.substr(Left).find('[', 1) == Text::npos) {
      if (Type == "uint8_t") {
        F.Bytes = N;
        F.Gap = generatedName(Name, "gap");
      } else {
        F.Elements = N;
        F.ElementBytes = scalarBytes(Type);
      }
    }
  }
  if (!Tail.empty())
    return std::nullopt;
  return F;
}

bool slot(Text Name) {
  return generatedName(Name, "var_m") || generatedName(Name, "var_");
}

// The base specifier of a plain member, without pointer stars, qualifiers
// or attributes. Keep the name and any array bounds at their source offsets.
Text plainMemberType(const Field &F, Text Decl, const Scope &Body) {
  if (!F.Type.empty())
    return F.Type;
  if (F.Array)
    return F.Bytes ? "uint8_t" : Text{};
  const auto Type = Decl.substr(0, Decl.find(' '));
  if (Decl.size() == Type.size() + F.Name.size() + 2 &&
      Body.RecordTypes.contains(Type))
    return Type;
  return {};
}

struct MemberAccess {
  const Field *Member;
  Text Type;
  size_t Begin, End;
  uint64_t Delta;
};

// The full C emitter addresses a region as ((char*)&frameN + bytes).
// Preserve both sides of that expression: a load has a width; an argument
// has only the bounds and alignment established for its actual consumer.
struct FrameAddress {
  const Field *Member;
  Text Before, After;
  unsigned Offset;
};

std::optional<FrameAddress> frameAddress(Text Line, size_t Root, Text Storage,
                                         std::span<const Field> Fields) {
  Text Prefix = Line.substr(0, Root);
  if (!Prefix.ends_with(")&"))
    return std::nullopt;
  Prefix.remove_suffix(2);
  if (!Prefix.ends_with('*'))
    return std::nullopt;
  Prefix.remove_suffix(1);
  if (Prefix.ends_with(' '))
    Prefix.remove_suffix(1);
  if (Prefix.ends_with("uint8_t"))
    Prefix.remove_suffix(7);
  else if (Prefix.ends_with("int8_t"))
    Prefix.remove_suffix(6);
  else if (Prefix.ends_with("char"))
    Prefix.remove_suffix(4);
  else
    return std::nullopt;
  if (!Prefix.ends_with("(("))
    return std::nullopt;
  Prefix.remove_suffix(2);
  Text Rest = Line.substr(Root + Storage.size());
  if (!take(Rest, " + "))
    return std::nullopt;
  const auto Close = Rest.find(')');
  if (Close == Text::npos)
    return std::nullopt;
  const Text Number = Rest.substr(0, Close);
  const unsigned Offset = number(Number);
  if (!Offset && Number != "0")
    return std::nullopt;
  const auto It = std::upper_bound(
      Fields.begin(), Fields.end(), Offset,
      [](uint64_t At, const Field &F) { return At < F.Offset; });
  if (It == Fields.begin())
    return std::nullopt;
  const auto &F = *(It - 1);
  if (Offset >= F.Offset + F.Bytes)
    return std::nullopt;
  return FrameAddress{&F, Prefix, Rest.substr(Close + 1), Offset};
}

// Match the entire fixed-width access, not merely a constant displacement.
std::optional<MemberAccess> containedAccess(Text Line, const FrameAddress &A) {
  Text Prefix = A.Before;
  if (!Prefix.ends_with(" *)"))
    return std::nullopt;
  Prefix.remove_suffix(3);
  const size_t Start = Prefix.rfind("*(");
  if (Start == Text::npos || !simpleUse(Line.substr(0, Start), A.After))
    return std::nullopt;
  const auto Type = Prefix.substr(Start + 2);
  const unsigned Width = scalarBytes(Type);
  const auto &F = *A.Member;
  if (!Width || A.Offset % Width ||
      uint64_t(A.Offset) + Width > F.Offset + F.Bytes)
    return std::nullopt;
  return MemberAccess{&F, Type, Start, Line.size() - A.After.size() - 1,
                      A.Offset - F.Offset};
}

// A complete, erased argument can point at a member by byte offset. Never
// substitute a narrower subobject for the pointer or infer an access width
// from the offset. This spelling still pins the entire layout.
bool erasedMember(const FrameAddress &A) {
  if (A.Member->Gap || A.Offset != A.Member->Offset)
    return false;
  Text Before = A.Before;
  constexpr Text Cast = "(uintptr_t)(";
  if (!Before.ends_with(Cast))
    return false;
  Before.remove_suffix(Cast.size());
  constexpr Text Word = "(uint64_t)";
  if (Before.ends_with(Word))
    Before.remove_suffix(Word.size());
  return (Before.ends_with('(') || Before.ends_with(", ")) &&
         (A.After.starts_with("))") || A.After.starts_with("), "));
}

bool erasedCast(Text Prefix, Text After) {
  return (Prefix.ends_with("(uintptr_t)(&") && After.starts_with(')')) ||
         Prefix.ends_with("(uintptr_t)&") || Prefix.ends_with("(void *)&") ||
         Prefix.ends_with("(const void *)&");
}

bool endsArgument(Text Before, Text After) {
  if (Before.ends_with("(uintptr_t)(&") && !take(After, ")"))
    return false;
  return !After.empty() && Text(",);").find(After.front()) != Text::npos;
}

// One backing array with local views is not a set of independent objects.
// A signed view of an unsigned element may name that element, not a second
// indexable array. A named byte tail may have its own erased address.
struct StackViews {
  enum class Access { Scalar, Narrow, AddressOnly };
  struct Element {
    Text Type;
    uint64_t Index;
    Access Kind;
  };
  struct ValueUse {
    Text Member;
    size_t Begin, End, Identifier;
    uint64_t Index;
    size_t Cast = 0;
    bool Wrapped = false;
  };
  std::map<Text, Element> Elements;
  std::vector<StackEdit> Edits;
  std::vector<ValueUse> Values;
  Text Suffix, Type;
  uint64_t First = 0;
  bool Address = false;
  bool Interior = false;

  void prepare(const std::vector<Field> &Fields, uint64_t Bytes,
               unsigned Alignment) {
    if (Fields.size() < 2 || Fields.front().Type.empty() || !Alignment)
      return;
    const auto &Base = Fields.front();
    Type = Base.Type;
    size_t MemberIndex = 0;
    for (const auto &F : Fields) {
      if (F.Gap)
        continue;
      const uint64_t Index = F.Offset / Base.Bytes;
      if (MemberIndex++ == 1 && !F.Type.empty()) {
        Suffix = F.Name;
        First = Index;
      }
      if (F.Type.empty()) {
        if (F.Offset % Base.Bytes == 0)
          Elements.emplace(F.Name,
                           Element{"uint8_t", Index, Access::AddressOnly});
        continue;
      }
      // No unaccounted member or tail padding.
      if (F.Bytes > Alignment || Bytes % F.Bytes || F.Bytes < Base.Bytes) {
        Elements.clear();
        return;
      }
      const bool Whole = F.Bytes == Base.Bytes;
      Elements.emplace(F.Name,
                       Element{Whole ? F.Type : Type, Index,
                               Whole ? Access::Scalar : Access::Narrow});
    }
  }

  void contained(const MemberAccess &Use, size_t Start, const Field &Base) {
    const auto It = Elements.find(Use.Member->Name);
    if (Use.Type != Type || It == Elements.end() || It->second.Type != Type) {
      Elements.clear();
      return;
    }
    const auto Index = It->second.Index + Use.Delta / Base.Bytes;
    Interior |= Index > First;
    Values.push_back({Use.Member->Name, Start + Use.Begin, Start + Use.End + 1,
                      Text::npos, Index});
  }

  void member(Text Name, Text Prefix, Text Before, Text After, size_t At,
              bool Erased) {
    const auto It = Elements.find(Name);
    if (It == Elements.end() || After.empty() ||
        (It->second.Kind == Access::AddressOnly &&
         (!Erased || Text(",);").find(After.front()) == Text::npos))) {
      Elements.clear();
      return;
    }
    const auto &E = It->second;
    size_t Begin = Prefix.size();
    if (Erased) {
      // Pass the pointer value, not the address of the new pointer.
      Address = true;
      if (Name != Suffix)
        Suffix = {};
      Edits.push_back({Begin - 1, At, {}});
      return;
    }
    if (Before.find('&') != Text::npos) {
      const auto Load = "*(" + std::string(E.Type) + " *)&";
      if (Prefix.ends_with(Load))
        Begin -= Load.size();
      else {
        Before = leftTrim(Before);
        if (E.Kind != Access::Scalar || !take(Before, "&&") ||
            !leftTrim(Before).empty()) {
          Elements.clear();
          return;
        }
      }
    } else if (E.Kind != Access::Scalar) {
      Elements.clear();
      return;
    }
    // Do not turn division into a comment, or value updates into pointer
    // updates. The postfix operators have higher precedence than '*'.
    const auto Rest = leftTrim(After);
    if (!Begin || Prefix[Begin - 1] == '/' || Rest.starts_with("++") ||
        Rest.starts_with("--") || Rest.starts_with("/*") ||
        Rest.starts_with("//")) {
      Elements.clear();
      return;
    }
    ValueUse Use{Name, Begin, At + Name.size(), At, E.Index};
    if (E.Index && !Suffix.empty()) {
      const auto Cast = "(" + std::string(Type) + ")";
      const Text Left = Prefix.substr(0, Begin);
      Use.Wrapped = Left.ends_with(Cast + '(') && After.starts_with(')');
      if (Use.Wrapped || Left.ends_with(Cast)) {
        Use.Cast = Cast.size() + size_t(Use.Wrapped);
        // The cast in return(T)x is also a token separator.
        if (Begin > Use.Cast && word(Left[Begin - Use.Cast - 1])) {
          Use.Cast = 0;
          Use.Wrapped = false;
        }
        if (E.Type != Type && !Type.starts_with('u'))
          Suffix = {};
      } else if (E.Type != Type) {
        Suffix = {};
      }
      Interior |= E.Index > First;
    }
    Values.push_back(Use);
  }

  bool complete(const StackLayout &Frame,
                const std::vector<Field> &Fields) const {
    if (!Address || Elements.empty())
      return false;
    unsigned Live = 0;
    for (const auto &F : Fields) {
      if (!Frame.Uses.at(F.Name).empty())
        ++Live;
      else if (!F.Type.empty())
        return false;
    }
    return Live > 1;
  }

  // Subscripts are independent of separation. Only a matched IR proof
  // allows the suffix to become an object of its own.
  bool project(StackLayout &Frame, const std::vector<Field> &Fields,
               uint64_t Bytes, unsigned Alignment, const StackProof &Proof) {
    if (!Interior)
      Suffix = {};
    const auto &Base = Fields.front();
    const uint64_t Offset = First * Base.Bytes;
    const bool Split =
        !Proof.Whole && !Suffix.empty() && Offset > Base.Bytes &&
        Offset % Alignment == 0 && Proof.Bytes == int64_t(Bytes) &&
        Proof.ScalarBytes == Base.Bytes && Proof.Offset == int64_t(Offset);
    if (!Suffix.empty()) {
      Frame.Array = Suffix;
      for (const auto &F : Fields)
        if (F.Offset) {
          const auto &Rows = Frame.Uses.at(F.Name);
          Frame.ArrayUses.insert(Frame.ArrayUses.end(), Rows.begin(),
                                 Rows.end());
        }
      std::sort(Frame.ArrayUses.begin(), Frame.ArrayUses.end());
    }
    for (const auto &Use : Values) {
      const auto Index = Elements.at(Use.Member).Index;
      const bool Indexed = Index && !Suffix.empty();
      if (Use.Identifier == Text::npos) {
        std::string Name(Indexed ? Suffix : Use.Member);
        if (!Split || Index)
          Name +=
              "[" + std::to_string(Use.Index - (Indexed ? First : Index)) + "]";
        Edits.push_back({Use.Begin, Use.End, std::move(Name)});
      } else if (Indexed) {
        Edits.push_back({Use.Begin - Use.Cast, Use.Identifier, {}});
        Edits.push_back(
            {Use.Identifier, Use.End,
             std::string(Suffix) + "[" + std::to_string(Index - First) + "]"});
        if (Use.Wrapped)
          Edits.push_back({Use.End, Use.End + 1, {}});
      } else {
        Edits.push_back({Use.Begin, Use.Identifier, Split ? "" : "*"});
      }
    }
    Frame.Edits = std::move(Edits);
    return Split;
  }
};

struct Declaration {
  size_t Indent;
  Alignment Align;
  Text Tag, Close;
};

std::optional<Declaration> declaration(Text First, Text Last) {
  Text Open = leftTrim(First);
  const auto Indent = First.size() - Open.size();
  const auto Align = readAlignment(Open);
  if (!Indent || !take(Open, "struct ") || !Open.ends_with('{'))
    return std::nullopt;
  Open.remove_suffix(1);
  Text Tag;
  if (!Open.empty()) {
    if (!Open.ends_with(' '))
      return std::nullopt;
    Open.remove_suffix(1);
    if (!generatedName(Open, "frame_") || Open.ends_with('_'))
      return std::nullopt;
    Tag = Open;
  }
  Text Close = leftTrim(Last);
  if (Close.size() == Last.size() || !take(Close, "} ") ||
      !Close.ends_with(';'))
    return std::nullopt;
  Close.remove_suffix(1);
  if (!storageName(Close) || (Close == "stack_storage") != !Tag.empty())
    return std::nullopt;
  return Declaration{Indent, Align, Tag, Close};
}

// References from the same token walk used for the ordinary record. Keep
// the identifier out of the replacement when removing its qualifier.
struct RecordUse {
  size_t Field, Row, Edit;
  size_t Begin, Member, End; // Member is zero for a byte offset from the base.
  size_t ZeroEnd = 0; // Exclusive field index, zero if not a proved fill.
  const StackProof::Zero *Nested = nullptr;
};

// Decode only a complete, standalone intrinsic statement in this exact
// render. A matching name or a source-looking call is never evidence.
size_t zeroEnd(const Lines &Code, const Scope &Body, RecordUse &Use,
               std::span<const Field> Fields, size_t Known,
               const StackProof &Proof, size_t Indent) {
  if (Proof.Zeros.empty() ||
      Code.Starts[Use.Row] + Indent + Text("memset(&").size() != Use.Begin)
    return 0;
  const size_t Begin = Code.Starts[Use.Row] + Indent;
  const size_t End = Code.Starts[Use.Row] + Code[Use.Row].size();
  const auto At = std::lower_bound(
      Proof.Zeros.begin(), Proof.Zeros.end(), Begin,
      [](const auto &Z, size_t B) { return Z.Begin < int64_t(B); });
  if (At == Proof.Zeros.end() || At->Begin != int64_t(Begin) ||
      At->End != int64_t(End) || At->Offset < 0 || At->Bytes <= 0 ||
      At->Offset > Proof.Bytes - At->Bytes ||
      Code.Source.substr(Begin, Use.Begin - Begin) != "memset(&" ||
      leftTrim(Code[Use.Row]).size() != End - Begin)
    return 0;
  // Never turn an unbraced conditional statement into two statements.
  size_t Row = Use.Row;
  while (Row && leftTrim(Code[Row - 1]).empty())
    --Row;
  if (!Row || Code[Row - 1].find("//") != Text::npos ||
      (!Code[Row - 1].ends_with(';') && !Code[Row - 1].ends_with('{')))
    return 0;

  Text Tail = Code.Source.substr(Use.End, End - Use.End);
  const auto &Slot = Fields[Use.Field];
  if (!At->Pointers.empty()) {
    // The recorder names the exact containing slot and its current type.
    // Do not reconstruct its offset by counting other opaque declarations.
    if (At->Pointers.size() < 2 || At->Offset % 8 ||
        uint64_t(At->Bytes) != 8 * At->Pointers.size() ||
        At->Slot != Slot.Name || !slot(Slot.Name) || Slot.Array ||
        !Slot.Type.empty() || At->Record.empty() ||
        plainMemberType(Slot, leftTrim(Code[Slot.Row]), Body) != At->Record ||
        !take(Tail, ".") || !take(Tail, At->Pointers.front()))
      return 0;
    std::set<Text> Names;
    for (const auto &Name : At->Pointers)
      if (Name.empty() || !letter(Name.front()) ||
          !std::all_of(Name.begin(), Name.end(), word) ||
          !Names.insert(Name).second)
        return 0;
  } else if (Use.Field >= Known || Slot.Offset != uint64_t(At->Offset)) {
    return 0;
  }
  if (!take(Tail, ", 0, ") || !Tail.ends_with(");"))
    return 0;
  Tail.remove_suffix(2);
  const int Base = take(Tail, "0x") ? 16 : 10;
  uint64_t Count = 0;
  const auto [Last, Error] =
      std::from_chars(Tail.data(), Tail.data() + Tail.size(), Count, Base);
  if (Error != std::errc{} || Last != Tail.data() + Tail.size() ||
      Count != uint64_t(At->Bytes) || (Base == 10 && Tail.starts_with('0')))
    return 0;

  if (!At->Pointers.empty()) {
    Use.Nested = &*At;
    return Use.Field + 1;
  }
  size_t Next = Use.Field;
  for (uint64_t Remaining = Count; Remaining;) {
    if (Next >= Known)
      return 0;
    const auto &F = Fields[Next++];
    if (!F.Type.starts_with('u') || !slot(F.Name) || F.Bytes > Remaining ||
        F.Offset != uint64_t(At->Offset) + Count - Remaining)
      return 0;
    Remaining -= F.Bytes;
  }
  return Next > Use.Field + 1 ? Next : 0;
}

void expandZero(const Lines &Code, const RecordUse &Use,
                std::span<const Field> Fields, size_t Indent,
                StackLayout &Frame) {
  const size_t Begin = Code.Starts[Use.Row] + Indent;
  const size_t End = Code.Starts[Use.Row] + Code[Use.Row].size();
  const std::string Prefix = Frame.KeepStorage ? "frame." : "";
  Frame.Edits[Use.Edit] = {Begin, Use.Member, Prefix};
  std::string Text = " = 0;";
  for (size_t I = Use.Field + 1; I < Use.ZeroEnd; ++I) {
    Text += "\n" + std::string(Indent, ' ') + Prefix;
    Text += Fields[I].Name;
    Text += " = 0;";
    auto &Rows = Frame.Uses.at(Fields[I].Name);
    Rows.insert(std::lower_bound(Rows.begin(), Rows.end(), int(Use.Row)),
                int(Use.Row));
  }
  size_t After = Use.End;
  if (Use.Nested) {
    const auto &Names = Use.Nested->Pointers;
    After += 1 + Names.front().size();
    for (size_t I = 1; I < Names.size(); ++I)
      Text += "\n" + std::string(Indent, ' ') + Prefix + Use.Nested->Slot +
              "." + Names[I] + " = 0;";
  }
  Frame.Edits.push_back({After, End, std::move(Text)});
}

void byteAddresses(const Lines &Code, const Scope &Body, StackLayout &Frame) {
  // HighC can spell a byte address through a void * parameter. Keep the
  // original load/store and its operand token, but use standard C arithmetic.
  std::set<Text> BytePointers;
  for (const auto &T : Body.Names) {
    const auto Name = T.text(Code.Source);
    const auto Before = Code.Source.substr(0, T.Begin);
    auto After = Code.Source.substr(T.End);
    if (T.Begin < Body.Header) {
      if ((Before.ends_with(", void* ") || Before.ends_with("(void* ")) &&
          (After.starts_with(',') || After.starts_with(')')))
        BytePointers.insert(Name);
      continue;
    }
    if (!BytePointers.contains(Name) || !Before.ends_with(" *)(") ||
        !take(After, " + 0x"))
      continue;
    const auto Stop = After.find_first_not_of("0123456789abcdefABCDEF");
    if (Stop && Stop != Text::npos && After[Stop] == ')')
      Frame.Edits.push_back({T.Begin - 1, T.Begin, "((uint8_t *)"});
  }
}

bool calls(Text Before, Text Callee) {
  return Before.ends_with(Callee) &&
         (Before.size() == Callee.size() ||
          !word(Before[Before.size() - Callee.size() - 1]));
}

// Match a later argument of a proved call. Do not count commas inside
// LLVMC type queries, casts or quoted format strings.
bool argument(Text Before, Text Callee, unsigned Index) {
  const auto At = Before.rfind(Callee);
  if (At == Text::npos ||
      !calls(Before.substr(0, At + Callee.size()), Callee) ||
      !Before.ends_with(", "))
    return false;
  const auto Prefix = Before.substr(At + Callee.size());
  Tokens Scan(Prefix);
  Token T;
  unsigned Depth = 0;
  while (Scan.next(T, true)) {
    const char C = Prefix[T.Begin];
    if (C == '(')
      ++Depth;
    else if (C == ')') {
      if (!Depth)
        return false;
      --Depth;
    } else if (C == ',' && !Depth) {
      if (!Index)
        return false;
      --Index;
    } else if (C == ';' || C == '{' || C == '}') {
      return false;
    }
  }
  return Scan.complete() && !Depth && !Index;
}

// For a proved %d or %i operand LLVMC can still print the Win64 carrier,
// not the promoted int read by the formatter. Keep the operand token.
void signedDecimal(Text Line, size_t Start, const std::set<Text> &Carriers,
                   StackLayout &Frame) {
  const auto Last = Line.rfind(", ");
  if (Last != Text::npos && Line.ends_with(");") && Last + 4 < Line.size()) {
    const auto Value = Line.substr(Last + 2, Line.size() - Last - 4);
    if (Carriers.contains(Value) &&
        argument(Line.substr(0, Last + 2), "_snwprintf(", 3)) {
      Frame.Edits.push_back({Start + Last + 1, Start + Last + 2, " (int32_t)"});
      return;
    }
  }
  constexpr Text Carrier = ", (uint64_t)(";
  const auto At = Line.rfind(Carrier);
  if (At == Text::npos || !Line.ends_with("));") ||
      At + Carrier.size() >= Line.size() - 3)
    return;
  auto Value = Line.substr(At + Carrier.size());
  Value.remove_suffix(3);
  const bool Narrow = take(Value, "(uint32_t)(");
  if (Narrow) {
    if (!Value.ends_with(')'))
      return;
    Value.remove_suffix(1);
  }
  if (Value.empty() || !std::all_of(Value.begin(), Value.end(), word))
    return;
  const auto Begin = Start + At + 2;
  if (!Narrow) {
    Frame.Edits.push_back(
        {Begin, Begin + Text("(uint64_t)").size(), "(int32_t)"});
    return;
  }
  const size_t Name = Start + size_t(Value.data() - Line.data());
  Frame.Edits.push_back({Begin, Name, "(int32_t)"});
  Frame.Edits.push_back({Name + Value.size(), Start + Line.size() - 2, {}});
}

bool borrowedUses(const Lines &Code, const Scope &Body,
                  std::span<const RecordUse> Uses, std::span<const Text> Roles,
                  std::span<const Field> Fields, size_t Indent,
                  StackLayout &Frame) {
  // LLVMC declares its register carriers before the record. Cast only
  // a matching wider or unsigned declaration, not a promoted int.
  std::set<Text> Carriers;
  for (size_t I = 1; I < Body.Names.size(); ++I) {
    const auto &Name = Body.Names[I], &Type = Body.Names[I - 1];
    if (Name.Begin >= Body.Header)
      break;
    if (Name.Begin == Type.End + 1 && Code.Source[Type.End] == ' ' &&
        (scalarBytes(Type.text(Code.Source)) == 8 ||
         Type.text(Code.Source) == "uint32_t"))
      Carriers.insert(Name.text(Code.Source));
  }
  Text Expected;
  size_t Argument = 0;
  for (const auto &U : Uses) {
    const auto Role = Roles[U.Field];
    const auto Start = Code.Starts[U.Row];
    const auto Line = Code[U.Row];
    auto Before = Line.substr(0, U.Begin - Start);
    auto After = Line.substr(U.End - Start);
    const auto &F = Fields[U.Field];
    const bool Byte = Role == "byte_output";
    const bool Output = Byte || Role == "word" || Role == "pointer_output";
    if (Output && !Before.ends_with('&')) {
      // Typed pointer outputs retain their exact type (including any
      // dereference or conversion on a subsequent value read).
      if (!Expected.empty() || (Byte && F.Bytes != 1) ||
          (Role != "pointer_output" && !simpleUse(Before, After)))
        return false;
      continue;
    }
    constexpr Text ByteLoad = "*(uint8_t *)&";
    if (Byte && F.Type == "uint64_t" && Before.ends_with(ByteLoad)) {
      Before.remove_suffix(ByteLoad.size());
      if (!Expected.empty() || !simpleUse(Before, After))
        return false;
      Frame.Edits[U.Edit] = {Start + Before.size(), U.Member, {}};
      continue;
    }
    if (Role == "handle") {
      if (leftTrim(Before).empty() && After == " = 0;")
        continue;
      if (U.ZeroEnd) {
        for (size_t I = U.Field; I < U.ZeroEnd; ++I)
          if (Roles[I] != "handle")
            return false;
        expandZero(Code, U, Fields, Indent, Frame);
        continue;
      }
    }
    // Only the immediate, erased address argument may change type. Do not
    // silently change pointer arithmetic, a subscript or a stored address.
    const bool Wrapped = Before.ends_with("(uintptr_t)(&");
    if (Wrapped) {
      Before.remove_suffix(Text("(uintptr_t)(&").size());
      if (!take(After, ")"))
        return false;
      Frame.Edits.push_back({U.End, U.End + 1, {}});
    } else if (Before.ends_with('&')) {
      Before.remove_suffix(1);
    } else {
      return false;
    }
    if (After.empty() || (After.front() != ',' && After.front() != ')'))
      return false;
    if (Output) {
      const bool Device = Role == "pointer_output";
      const Text Type = Device    ? "(struct _DEVICE_OBJECT **)"
                        : Wrapped ? "(uint64_t)"
                                  : "(uintptr_t)";
      if (!Expected.empty() || !Before.ends_with(Type))
        return false;
      Before.remove_suffix(Type.size());
      if (!argument(Before,
                    Device ? "IoCreateDevice(" : "HalGetInterruptVector(",
                    Device ? 6
                    : Byte ? 4
                           : 5) ||
          !After.starts_with(Byte ? ", " : ")"))
        return false;
      Frame.Edits[U.Edit] = {Start + Before.size(), U.Member,
                             !Device          ? "(uintptr_t)&"
                             : F.Type.empty() ? "&"
                                              : "(struct _DEVICE_OBJECT **)&"};
      continue;
    }
    Text Cast;
    bool Pointer = false;
    if (Role == "handle") {
      Cast = "(void **)";
      Pointer = true;
    } else if (Role == "unicode") {
      Cast = "(struct _UNICODE_STRING *)";
      Pointer = true;
    } else if (Role == "wide" || Role == "wide_view") {
      Cast = Before.ends_with("(wchar_t *)") ? "(wchar_t *)"
                                             : "(const uint16_t *)";
    } else {
      return false;
    }
    if (!Before.ends_with(Cast))
      return false;
    Before.remove_suffix(Cast.size());
    if (Role == "unicode" && Expected != "unicode") {
      if (Expected.empty() &&
          ((calls(Before, "IoDeleteSymbolicLink(") && After.starts_with(')')) ||
           (argument(Before, "IoCreateDevice(", 2) &&
            After.starts_with(", ")))) {
        Frame.Edits[U.Edit] = {Start + Before.size(), U.Member, "&"};
        continue;
      }
      if (!Expected.empty() || !After.starts_with(", "))
        return false;
      if (calls(Before, "RtlInitUnicodeString("))
        Expected = "wide";
      else if (calls(Before, "IoCreateSymbolicLink("))
        Expected = "unicode";
      else if (calls(Before, "IoCreateNotificationEvent(") ||
               calls(Before, "IoCreateSynchronizationEvent("))
        Expected = "handle";
      else
        return false;
      Argument = U.End + Wrapped + 2;
    } else if (Cast == "(wchar_t *)") {
      if (!Expected.empty() || !calls(Before, "_snwprintf(") ||
          !After.starts_with(", "))
        return false;
      signedDecimal(Line, Start, Carriers, Frame);
    } else {
      // The descriptor and its borrowed buffer/output must be the two
      // complete arguments of this call, not two independent cast matches.
      if (Expected != (Pointer ? Role : "wide") ||
          Start + Before.size() != Argument || !After.starts_with(')'))
        return false;
      Expected = {};
    }
    Frame.Edits[U.Edit] = {Start + Before.size(), U.Member, Pointer ? "&" : ""};
  }
  return Expected.empty();
}

// A named scalar can also appear as a smaller load or store. Keep the
// cast, but require a complete access within this word. An address used
// in arithmetic is not an erased call argument.
bool wordMember(Text Before, Text After, bool Scalar) {
  if (erasedCast(Before, After))
    return endsArgument(Before, After);
  if (!Scalar || !Before.ends_with('&'))
    return Scalar;
  constexpr Text Bytes = "((uint8_t *)&";
  unsigned Delta = 0;
  if (Before.ends_with(Bytes)) {
    Before.remove_suffix(Bytes.size());
    if (!take(After, " + "))
      return false;
    const auto End = After.find(')');
    Delta = number(After.substr(0, End));
    if (End == Text::npos || !Delta)
      return false;
    After.remove_prefix(End + 1);
  } else {
    Before.remove_suffix(1);
  }
  if (!Before.ends_with(" *)"))
    return false;
  Before.remove_suffix(3);
  const auto At = Before.rfind("*(");
  if (At == Text::npos)
    return false;
  const auto Width = scalarBytes(Before.substr(At + 2));
  if (!Width || Delta > 8 - Width || Delta % Width)
    return false;
  Before = Before.substr(0, At);
  return simpleUse(Before, After) || (Before.ends_with(" = ") && After == ";");
}

// A separate proof of consecutive independent words, not an inference
// from alignment or names. A partially addressed word keeps one object;
// a final, otherwise invisible byte run still contributes its full size.
std::optional<StackLayout>
wordLocals(const Lines &Code, const Scope &Body, size_t Indent,
           std::span<const Field> Fields, std::span<const RecordUse> Uses,
           const StackProof &Proof, StackLayout Frame) {
  const auto Count = Proof.Objects.size();
  if (Count > Fields.size() || Proof.Bytes % 8 || !Proof.Zeros.empty())
    return std::nullopt;
  const auto Extent = [&](size_t I) -> uint64_t {
    return I + 1 == Count ? uint64_t(Proof.Bytes) - Fields[I].Offset : 8;
  };
  for (size_t I = 0; I < Count; ++I) {
    const auto &F = Fields[I];
    if (Proof.Objects[I].Offset != int64_t(I * 8) || F.Offset != I * 8 ||
        !slot(F.Name) || F.Bytes < 8 || F.Bytes > Extent(I) || F.Bytes % 8)
      return std::nullopt;
  }
  for (const auto &U : Uses) {
    if (U.Field >= Count)
      return std::nullopt;
    const auto &F = Fields[U.Field];
    const auto Row = Code[U.Row];
    const auto Start = Code.Starts[U.Row];
    const bool Tail = Extent(U.Field) > 8;
    if (U.Member) {
      if (!wordMember(Row.substr(0, U.Begin - Start), Row.substr(U.End - Start),
                      !Tail && !F.Array))
        return std::nullopt;
      continue;
    }
    // A reference through (char *)&record must resolve to the very same
    // slot and fit it completely, even for a load of just the high half.
    const auto A = frameAddress(Row, U.Begin - Start, Frame.Storage, Fields);
    if (!A || A->Offset - F.Offset >= 8)
      return std::nullopt;
    auto &Edit = Frame.Edits[U.Edit];
    std::string Name(F.Name);
    if (const auto Access = containedAccess(Row, *A)) {
      if (Access->Delta + scalarBytes(Access->Type) > 8)
        return std::nullopt;
      if (Tail)
        Name += "[0]";
      if (Access->Delta) {
        Edit = {U.Begin, Start + Access->End,
                Name + " + " + std::to_string(Access->Delta)};
      } else {
        if (Access->Type != (F.Array ? "uint64_t" : F.Type))
          Name = "*(" + std::string(Access->Type) + " *)&" + Name;
        Edit = {Start + Access->Begin, Start + Access->End + 1,
                std::move(Name)};
      }
    } else if (erasedMember(*A)) {
      Edit = {Start + A->Before.size(), Start + Row.size() - A->After.size(),
              "&" + Name};
    } else {
      return std::nullopt;
    }
    auto &Rows = Frame.Uses.at(F.Name);
    const auto It = std::lower_bound(Rows.begin(), Rows.end(), int(U.Row));
    if (It == Rows.end() || *It != int(U.Row))
      Rows.insert(It, int(U.Row));
  }
  const auto Remove = [&](size_t Row) {
    Frame.Edits.push_back({Code.Starts[Row], Code.Starts[Row + 1], {}, true});
  };
  for (size_t I = 0; I < Fields.size(); ++I) {
    const auto &F = Fields[I];
    if (I >= Count) {
      if (!F.Array || !Frame.Uses.at(F.Name).empty())
        return std::nullopt;
      Remove(F.Row);
      continue;
    }
    if (Frame.Uses.at(F.Name).empty())
      return std::nullopt;
    const size_t Start = Code.Starts[F.Row], Stop = Code.Starts[F.Row + 1] - 1;
    const auto Decl = leftTrim(Code[F.Row]);
    const size_t Name = Stop - Decl.size() + Decl.find(' ') + 1;
    Frame.Edits.push_back({Start + Indent, Name,
                           F.Array ? "uint64_t " : std::string(F.Type) + " "});
    if (F.Array || Extent(I) > 8)
      Frame.Edits.push_back(
          {Name + F.Name.size(), Stop,
           Extent(I) > 8 ? "[" + std::to_string(Extent(I) / 8) + "];" : ";"});
  }
  Remove(Code.row(Body.Header));
  Remove(Code.row(Body.Close));
  byteAddresses(Code, Body, Frame);
  return Frame;
}

// A proved GNU/Linux x86-64 status object. Do not project bytes outside
// the record, unrecognised member uses or address arithmetic.
static std::optional<StackLayout>
statusLocal(const Lines &Code, const Scope &Body, const Declaration &Header,
            std::span<const Field> Fields, std::span<const RecordUse> Uses,
            const StackProof &Proof, StackLayout Frame) {
  // The sole borrower uses the native record. Its alignment covers
  // every remaining read; no address or stride reaches the padding.
  constexpr unsigned Bytes = 144;
  if (Proof.Objects.front().Offset || Proof.Bytes < Bytes ||
      Proof.Bytes >= Bytes + 16 || Header.Align.Bytes < 8 || Fields.empty() ||
      !slot(Fields.front().Name) || !Fields.front().Array ||
      !Proof.Zeros.empty() ||
      Code.Source.substr(0, Body.Header).find("\n#include <sys/stat.h>\n") ==
          Text::npos)
    return std::nullopt;
  const auto &Base = Fields.front();
  const auto Name = std::string(Base.Name);
  const auto Suffix = Name + "_tail";
  const auto Padding = Proof.Bytes - Bytes;
  if (Padding && Code.Source.find(Suffix) != Text::npos)
    return std::nullopt;
  unsigned Bound = 0, Reads = 0;
  for (const auto &Use : Uses) {
    if (!Use.Member)
      return std::nullopt;
    const auto &F = Fields[Use.Field];
    auto &Edit = Frame.Edits[Use.Edit];
    const auto Before =
        Code[Use.Row].substr(0, Use.Begin - Code.Starts[Use.Row]);
    const auto After = Code.Source.substr(Use.End);
    if (!Use.Field) {
      constexpr Text Cast = "(struct stat *)&";
      if (!Before.ends_with(Cast))
        return std::nullopt;
      const auto Call = Before.substr(0, Before.size() - Cast.size());
      if ((!argument(Call, "stat(", 1) && !argument(Call, "lstat(", 1) &&
           !argument(Call, "fstat(", 1)) ||
          !After.starts_with(')') || ++Bound != 1)
        return std::nullopt;
      Edit.Begin = Use.Begin - Cast.size();
      Edit.Text = "&";
      continue;
    }
    if (!Bound || !(Before.ends_with("(") || Before.ends_with("return ")) ||
        !After.starts_with(" == ") || F.Array || F.Bytes != 4 ||
        (F.Type != "int32_t" && F.Type != "uint32_t"))
      return std::nullopt;
    Text FieldName;
    switch (F.Offset) {
    case 24:
      FieldName = "st_mode";
      break;
    case 28:
      FieldName = "st_uid";
      break;
    case 32:
      FieldName = "st_gid";
      break;
    default:
      return std::nullopt;
    }
    Edit.End = Use.End;
    Edit.Text =
        "(" + std::string(F.Type) + ")" + Name + "." + std::string(FieldName);
    ++Reads;
  }
  if (!Reads || Bound != 1)
    return std::nullopt;
  const auto Remove = [&](size_t Row) {
    Frame.Edits.push_back({Code.Starts[Row], Code.Starts[Row + 1], {}, true});
  };
  const auto Start = Code.Starts[Base.Row];
  const auto At = size_t(Base.Name.data() - Code.Source.data());
  Frame.Edits.push_back({Start + Header.Indent, At, "struct stat "});
  Frame.Edits.push_back({At + Name.size(), Code.Starts[Base.Row + 1], ";\n"});
  for (const auto &F : Fields.subspan(1)) {
    if (Padding && &F == &Fields.back()) {
      if (!F.Array || F.Offset > Bytes || !Frame.Uses.at(F.Name).empty())
        return std::nullopt;
      Frame.Edits.push_back(
          {Code.Starts[F.Row] + Header.Indent, Code.Starts[F.Row + 1],
           "uint8_t " + Suffix + "[" + std::to_string(Padding) + "];\n"});
    } else
      Remove(F.Row);
  }
  Remove(Code.row(Body.Header));
  Remove(Code.row(Body.Close));
  return Frame;
}

// Every projected type and start must have a counterpart in the complete
// record. A named tail is storage: join it only when the proof covers every
// byte and nothing independently observes that member.
std::optional<StackLayout>
objectLocals(const Lines &Code, const Scope &Body, const Declaration &Header,
             std::span<const Field> Fields, std::span<const RecordUse> Uses,
             size_t Known, const StackProof &Proof, StackLayout Frame) {
  const auto &Parts = Proof.Objects;
  if (Parts.size() < 2 || Parts.size() > Fields.size() || Proof.Bytes <= 0)
    return std::nullopt;
  const auto Indent = Header.Indent;
  const auto Remove = [&](size_t Row) {
    Frame.Edits.push_back({Code.Starts[Row], Code.Starts[Row + 1], {}, true});
  };
  std::vector<Text> Roles(Fields.size());
  size_t I = 0;
  // Offsets always refer to the original region. Only an exact, unused
  // leading gap can precede the first proved start, never a named local.
  if (Parts.front().Offset) {
    const auto &Prefix = Fields[I++];
    if (!Prefix.Gap || Parts.front().Offset != Prefix.Bytes ||
        !Frame.Uses.at(Prefix.Name).empty())
      return std::nullopt;
    Remove(Prefix.Row);
  }
  Text Buffer;
  int64_t Base = 0;
  for (size_t P = 0; P < Parts.size(); ++P) {
    const auto &[Offset, Kind] = Parts[P];
    const int64_t End =
        P + 1 < Parts.size() ? Parts[P + 1].Offset : Proof.Bytes;
    if (Offset < 0 || End <= Offset || End > Proof.Bytes || I == Fields.size())
      return std::nullopt;
    const auto &F = Fields[I];
    if (!slot(F.Name) || Frame.Uses.at(F.Name).empty() ||
        (I < Known && F.Offset != uint64_t(Offset)))
      return std::nullopt;
    Roles[I++] = Kind;
    const size_t Start = Code.Starts[F.Row], Stop = Code.Starts[F.Row + 1] - 1;
    const auto Decl = leftTrim(Code[F.Row]);
    const size_t Name = Stop - Decl.size() + Decl.find(' ') + 1;
    const int64_t Size = End - Offset;
    if (Kind == "pointer_output" || Kind == "byte_output" || Kind == "word") {
      Buffer = {};
      const bool Byte = Kind == "byte_output";
      if (F.Array || (Size != 8 && !(Byte && Size == 1)) ||
          (Size == 8 && Offset % 8) || F.Bytes > uint64_t(Size))
        return std::nullopt;
      if (Kind == "pointer_output") {
        constexpr Text Pointer = "_DEVICE_OBJECT* ";
        if (F.Type != "uint64_t" &&
            (!Body.RecordTypes.contains("_DEVICE_OBJECT") ||
             !Decl.starts_with(Pointer) ||
             Decl.size() != Pointer.size() + F.Name.size() + 1))
          return std::nullopt;
      } else if (Byte ? F.Bytes != 1 && F.Type != "uint64_t" : F.Bytes != 8) {
        return std::nullopt;
      }
      if (Byte && F.Type == "uint64_t")
        Frame.Edits.push_back({Start + Indent, Name, "uint8_t "});
      else
        Frame.Edits.push_back({Start + Indent, Stop - Decl.size(), {}});
      continue;
    }
    if (Kind == "handle" || Kind == "unicode") {
      Buffer = {};
      const bool Handle = Kind == "handle";
      if (Offset % 8 || Size != (Handle ? 8 : 16) ||
          (Handle ? F.Type != "uint64_t"
                  : plainMemberType(F, Decl, Body) != "_UNICODE_STRING"))
        return std::nullopt;
      Frame.Edits.push_back(
          {Start + Indent, Name, Handle ? "void *" : "_UNICODE_STRING "});
      continue;
    }
    if ((Kind != "wide" && Kind != "wide_view") || Offset % 2 || Size % 2 ||
        !F.Bytes ||
        (!F.Array && (!F.Type.starts_with('u') || Offset % F.Bytes)))
      return std::nullopt;
    int64_t Used = F.Bytes;
    while (Used < Size && I < Fields.size()) {
      const auto &Tail = Fields[I++];
      if (!Tail.Array || !Tail.Bytes || !Frame.Uses.at(Tail.Name).empty())
        return std::nullopt;
      Used += Tail.Bytes;
      Remove(Tail.Row);
    }
    if (Used != Size)
      return std::nullopt;
    const size_t After = Name + F.Name.size();
    if (Kind == "wide") {
      Buffer = F.Name;
      Base = Offset;
      size_t Next = P + 1;
      while (Next < Parts.size() && Parts[Next].Kind == "wide_view")
        ++Next;
      const int64_t Limit =
          Next < Parts.size() ? Parts[Next].Offset : Proof.Bytes;
      if (Limit <= Base || Limit > Proof.Bytes || Limit % 2)
        return std::nullopt;
      Frame.Edits.push_back({Start + Indent, Name, "wchar_t "});
      Frame.Edits.push_back(
          {After, Stop, "[" + std::to_string((Limit - Base) / 2) + "];"});
    } else {
      if (Buffer.empty())
        return std::nullopt;
      Frame.Edits.push_back({Start + Indent, Name, "wchar_t *const "});
      Frame.Edits.push_back({After, Stop,
                             " = &" + std::string(Buffer) + "[" +
                                 std::to_string((Offset - Base) / 2) + "];"});
      auto &Rows = Frame.Uses.at(Buffer);
      Rows.insert(std::lower_bound(Rows.begin(), Rows.end(), int(F.Row)),
                  int(F.Row));
    }
  }
  if (I != Fields.size())
    return std::nullopt;
  Remove(Code.row(Body.Header));
  Remove(Code.row(Body.Close));

  if (!borrowedUses(Code, Body, Uses, Roles, Fields, Indent, Frame))
    return std::nullopt;
  byteAddresses(Code, Body, Frame);
  return Frame;
}

std::optional<StackLayout> record(const Lines &Code, const Scope &Body,
                                  const StackProof &Proof) {
  const Text Source = Code.Source;
  const auto First = Code.row(Body.Header);
  const auto Last = Code.row(Body.Close);
  if (First + 1 >= Last || Last + 1 >= Code.Starts.size())
    return std::nullopt;
  const auto Header = declaration(Code[First], Code[Last]);
  if (!Header)
    return std::nullopt;
  const auto &[Indent, Align, Tag, Close] = *Header;

  StackLayout Frame;
  Frame.Header = Body.Header;
  Frame.Record = true;
  Frame.Storage = Close;
  bool Generated = !Tag.empty(), Automatic = true;
  size_t Exposures = 0;
  std::map<Text, uint64_t> Buffers;
  std::map<Text, size_t> Members;
  std::vector<Field> Fields;
  std::optional<uint64_t> Offset = 0;
  size_t Known = 0;
  for (size_t Row = First + 1; Row < Last; ++Row) {
    const auto Parsed = readField(Code[Row], Row, Indent);
    if (!Parsed || !Members.emplace(Parsed->Name, Fields.size()).second)
      return std::nullopt;
    auto &F = Fields.emplace_back(*Parsed);
    Frame.Uses[F.Name];
    const bool AtPlace = slot(F.Name) || F.Gap;
    Generated |= AtPlace;
    Automatic &= AtPlace;
    Exposures += Code[Row].find("][") != Text::npos;
    // An integer followed by unused padding can be an address-only
    // buffer. No implicit bytes between them, even after an opaque type.
    if (F.Gap && Fields.size() > 1 && Align.Bytes) {
      const auto &Prev = Fields[Fields.size() - 2];
      if (!Prev.Type.empty() && slot(Prev.Name) && F.Bytes % Prev.Bytes == 0)
        Buffers[Prev.Name] = uint64_t(Prev.Bytes) + F.Bytes;
    }
    if (!Offset)
      continue;
    // A typed array contributes to the record extent, but is not a byte
    // run. Do not extend the prefix used for views or transfer proofs.
    if (AtPlace && F.ElementBytes && *Offset % F.ElementBytes == 0) {
      *Offset += uint64_t(F.Elements) * F.ElementBytes;
      continue;
    }
    if (!F.Bytes || (F.Array ? !AtPlace : *Offset % F.Bytes != 0)) {
      Offset.reset();
      continue;
    }
    if (Known + 1 == Fields.size())
      ++Known;
    F.Offset = *Offset;
    *Offset += F.Bytes;
  }
  if (!Generated)
    return std::nullopt;

  // A known extent can prove a member alignment even when the record
  // contains an array that the scalar and byte-view rules cannot split.
  const auto Extent = Offset;
  if (Known != Fields.size())
    Offset.reset();

  StackViews Views;
  if (Automatic && Offset)
    Views.prepare(Fields, *Offset, Align.Bytes);
  const bool Words =
      Automatic && Offset && Proof.Bytes == int64_t(*Offset) &&
      Proof.Objects.size() > 1 &&
      std::all_of(Proof.Objects.begin(), Proof.Objects.end(),
                  [](const auto &P) { return P.Kind == "word"; });
  std::vector<RecordUse> References;
  bool Jumps = false;
  bool FrameTaken = false;
  bool Unbounded = false;
  bool KnownAlignment = true;
  // A backend may describe the first word of one address-only array
  // separately from its byte tail. Require the entire capacity, not a
  // guessed bound from the first transfer, and no use of that tail.
  bool BareBuffer =
      (Fields.size() == 1 && Fields.front().Array && !Fields.front().Gap) ||
      (Fields.size() == 2 && Offset &&
       Fields.front().Type.starts_with("uint") && Fields.back().Array &&
       !Fields.back().Gap && *Offset % Fields.front().Bytes == 0);
  for (size_t I = 0; I < Body.Names.size(); ++I) {
    const auto T = Body.Names[I];
    if (T.Begin >= Code.Starts[First] && T.Begin < Code.Starts[Last + 1])
      continue;
    const auto Name = T.text(Source);
    if (Name == "goto" || Name == "switch") {
      Jumps = true;
      if (T.Begin < Code.Starts[First])
        Views.Elements.clear();
    }
    if (Name != Frame.Storage) {
      FrameTaken |= Name == "frame";
      if (Name == "alignof" || Name == "_Alignof" || Name == "__alignof" ||
          Name == "__alignof__" || Name == "__builtin_assume_aligned" ||
          Name == "__builtin_is_aligned")
        return std::nullopt;
      if (Name == "__builtin_object_size" ||
          Name == "__builtin_dynamic_object_size" || Name == "decltype") {
        Unbounded = true;
        KnownAlignment = false;
      }
      if (Frame.Uses.contains(Name) || Name == Tag)
        return std::nullopt;
      continue;
    }
    const Text Prefix = Source.substr(0, T.Begin);
    if (T.Begin < Code.Starts[First] || !I || Prefix.ends_with('.') ||
        Prefix.ends_with("->"))
      return std::nullopt;
    const auto Row = Code.row(T.Begin);
    const auto Start = Code.Starts[Row];
    if (!Source.substr(T.End).starts_with('.')) {
      BareBuffer = false;
      const auto At = frameAddress(Code[Row], T.Begin - Start, Frame.Storage,
                                   std::span(Fields).first(Known));
      if (Words && At)
        References.push_back({size_t(At->Member - Fields.data()), Row,
                              Frame.Edits.size(), T.Begin, 0, T.End});
      const auto Access = At ? containedAccess(Code[Row], *At) : std::nullopt;
      if (Access && !Access->Member->Type.empty()) {
        const auto &F = *Access->Member;
        Buffers.erase(F.Name);
        std::string Spelling(F.Name);
        if (Access->Delta)
          Spelling += " + " + std::to_string(Access->Delta);
        Frame.Edits.push_back(
            {T.Begin, Start + Access->End, std::move(Spelling)});
        Frame.Uses.at(F.Name).push_back(int(Row));
        if (!Views.Elements.empty())
          Views.contained(*Access, Start, Fields.front());
      } else {
        // A bounded word inside a byte run may keep its original offset
        // spelling. This says nothing about whether to split the record.
        KnownAlignment &= Access.has_value() ||
                          (At && erasedMember(*At) &&
                           (Words || (Proof.Whole && Proof.Alignment > 0 &&
                                      At->Offset % Proof.Alignment == 0)));
        Unbounded = true;
        Frame.Edits.push_back({T.Begin, T.End, {}});
      }
      continue;
    }
    const auto Before = Prefix.substr(Body.Names[I - 1].End);
    if (++I == Body.Names.size() || Body.Names[I].Begin != T.End + 1)
      return std::nullopt;
    const auto Member = Body.Names[I].text(Source);
    const auto It = Members.find(Member);
    if (It == Members.end())
      return std::nullopt;
    const auto After = Source.substr(Body.Names[I].End);
    BareBuffer &= It->second == 0;
    Exposures += Before.find('&') != Text::npos ||
                 (Fields[It->second].Array && !After.starts_with('['));
    if (BareBuffer || Buffers.contains(Member) || !Views.Elements.empty()) {
      // In (uintptr_t)(&member + n) the addition still depends on the
      // original pointer's stride. Only the final result is erased.
      const bool Erased = erasedCast(Prefix, After);
      if (!Erased || !endsArgument(Prefix, After)) {
        Buffers.erase(Member);
        BareBuffer = false;
      }
      if (!Views.Elements.empty())
        Views.member(Member, Prefix, Before, After, T.End + 1, Erased);
    }
    Frame.Uses.at(Member).push_back(int(Row));
    if (!Proof.Objects.empty() || !Proof.Zeros.empty())
      References.push_back({It->second, Row, Frame.Edits.size(), T.Begin,
                            T.End + 1, Body.Names[I].End});
    Frame.Edits.push_back({T.Begin, T.End + 1, {}});
  }
  const bool Complete =
      !References.empty() && References.size() == Frame.Edits.size();
  if (Words && Complete && KnownAlignment && !Jumps)
    if (auto Locals =
            wordLocals(Code, Body, Indent, Fields, References, Proof, Frame))
      return Locals;
  const bool Matching = Automatic && !Words && Proof.Bytes > 0 &&
                        (!Offset || *Offset == uint64_t(Proof.Bytes));
  const bool Exact = Matching && !Unbounded && Complete;
  // A verified whole-field fill is not an address escape. If it was
  // the only reason to keep scalar fields together, ordinary local
  // projection can proceed. Other borrows keep their independent gates.
  size_t Fills = 0;
  bool Nested = false;
  if (Matching && !Proof.Zeros.empty()) {
    for (auto &Use : References) {
      const auto End = zeroEnd(Code, Body, Use, Fields, Known, Proof, Indent);
      // The independently attested member run leaves its parent intact,
      // even when a different access observes the record's base.
      if (!Exact && !Use.Nested)
        continue;
      Use.ZeroEnd = End;
      Fills += Use.ZeroEnd != 0;
      Nested |= Use.Nested != nullptr;
    }
    if (Fills)
      Views.Elements.clear();
  }
  const bool Address = Fills != Exposures;
  if (Exact && Offset && !Jumps && Known == Fields.size() &&
      Proof.Objects.size() == 1 &&
      Proof.Objects.front().Kind == "linux_x64_stat")
    if (auto Status =
            statusLocal(Code, Body, *Header, Fields, References, Proof, Frame))
      return Status;
  if (Exact && !Nested && !Jumps && !Proof.Objects.empty())
    if (auto Locals = objectLocals(Code, Body, *Header, Fields, References,
                                   Known, Proof, Frame))
      return Locals;
  if (Unbounded)
    Buffers.clear();
  for (size_t N = 1; N < Fields.size() && !Buffers.empty(); ++N)
    if (Frame.Uses.at(Fields[N - 1].Name).empty() ||
        !Frame.Uses.at(Fields[N].Name).empty())
      Buffers.erase(Fields[N - 1].Name);
  const bool SingleBuffer =
      Fields.size() == 2 && Buffers.contains(Fields.front().Name);
  const bool Shared = !Unbounded && Views.complete(Frame, Fields);
  const bool Split =
      Shared && Views.project(Frame, Fields, *Offset, Align.Bytes, Proof);
  const bool Whole = Proof.Whole && Automatic && Offset &&
                     Proof.Bytes == int64_t(*Offset) && KnownAlignment;
  const bool Aligned = (Split || Whole) && Proof.Alignment > 0 &&
                       Proof.Alignment <= Align.Bytes &&
                       std::has_single_bit(uint64_t(Proof.Alignment));
  // Re-spell only a complete run whose every use loses the pointer type
  // immediately. No indexing, sizeof or pointer stride may change.
  unsigned ElementBytes = 0;
  if (Whole && Aligned && BareBuffer && Address &&
      Proof.ElementBytes == Proof.Alignment && Proof.ElementBytes > 1 &&
      Proof.ElementBytes <= 8 && *Offset % Proof.ElementBytes == 0)
    ElementBytes = unsigned(Proof.ElementBytes);
  Frame.KeepStorage =
      Nested ||
      (!Shared && !ElementBytes &&
       (Unbounded || (Address && Fields.size() > 1 && !SingleBuffer)));
  std::string ArrayAlignment(Align.Spelling);
  if (Aligned) {
    unsigned Natural = Fields.front().Bytes;
    if (Frame.KeepStorage) {
      Natural = 1;
      for (const auto &F : Fields)
        if (!F.Type.empty())
          Natural = std::max(Natural, F.Bytes);
    } else if (!Shared &&
               (Fields.front().Array || SingleBuffer || ElementBytes)) {
      Natural = ElementBytes ? ElementBytes : 1;
    }
    ArrayAlignment = Proof.Alignment <= Natural
                         ? ""
                         : Align.with(std::to_string(Proof.Alignment));
  }

  if (Frame.KeepStorage) {
    // A whole-record use can invalidate every earlier abbreviation.
    if (FrameTaken || Frame.Uses.contains("frame"))
      return std::nullopt;
    const auto At = Body.Close + 2;
    Frame.Edits.push_back({At, At + Frame.Storage.size(), {}});
    for (auto &Edit : Frame.Edits) {
      if (!Unbounded && !Edit.Text.empty()) {
        Edit.Text.insert(0, "frame.");
        continue;
      }
      Edit.End = Edit.Begin + Frame.Storage.size();
      Edit.Text = "frame";
    }
  }
  if (Fills)
    for (const auto &Use : References)
      if (Use.ZeroEnd)
        expandZero(Code, Use, Fields, Indent, Frame);

  // A member rounds the size of the record and sets a minimum alignment
  // for the object. Match each gap without exceeding the projected bound.
  const unsigned ObjectAlignment =
      Aligned ? unsigned(Proof.Alignment) : Align.Bytes;
  const auto GapAlignment = [&](size_t I) -> unsigned {
    if (!Extent || Unbounded || I + 1 == Fields.size())
      return 0;
    const auto &Next = Fields[I + 1];
    if (Next.Array || Buffers.contains(Next.Name))
      return 0;
    // Only the first A-byte boundary after the preceding field can fit.
    for (unsigned A = ObjectAlignment; A > Fields[I].Bytes && A >= Next.Bytes;
         A /= 2)
      if (Next.Offset % A == 0 && *Extent % A == 0)
        return A;
    return 0;
  };
  bool HasMember = Frame.KeepStorage, MovedAlignment = false;
  Text RunType;
  size_t Columns = 0;
  const auto removeLine = [&](size_t Row) {
    Frame.Edits.push_back({Code.Starts[Row], Code.Starts[Row + 1], {}, true});
  };
  for (size_t I = 0; I < Fields.size(); ++I) {
    const auto &F = Fields[I];
    const size_t Row = F.Row, Start = Code.Starts[Row];
    const auto Decl = leftTrim(Code[Row]);
    const size_t Semicolon = Code.Starts[Row + 1] - 2;
    const auto TypeStart = Semicolon + 1 - Decl.size();
    const bool Unused = Frame.Uses.at(F.Name).empty();
    const bool Gap = Unused && F.Gap;
    const Text Previous = std::exchange(RunType, Text{});
    if (!Frame.KeepStorage &&
        (Gap || (ElementBytes && I) || (Shared && Unused && F.Array) ||
         (!Frame.Array.empty() && F.Name != Frame.Array && I))) {
      removeLine(Row);
      continue;
    }
    if (Shared) {
      const auto &Base = Fields.front();
      const auto &E = Views.Elements.at(F.Name);
      const size_t At = TypeStart + Decl.find(' ') + 1;
      if (Split && !E.Index) {
        Frame.Edits.push_back({Start + Indent, TypeStart, {}});
        HasMember = true;
        continue;
      }
      std::string Prefix, Suffix;
      if (!E.Index || Split) {
        Prefix = ArrayAlignment + std::string(Base.Type) + " ";
        Suffix = "[" + std::to_string(*Offset / Base.Bytes - E.Index) + "];";
      } else {
        const auto Type = Frame.Array.empty() ? E.Type : Base.Type;
        Prefix = std::string(Type) + " *const ";
        const std::string Cast =
            Type == Base.Type ? "" : "(" + std::string(Type) + " *)";
        Suffix = " = " + Cast + "&" + std::string(Base.Name) + "[" +
                 std::to_string(E.Index) + "];";
      }
      Frame.Edits.push_back({Start + Indent, At, std::move(Prefix)});
      Frame.Edits.push_back(
          {At + F.Name.size(), Semicolon + 1, std::move(Suffix)});
    } else if (const auto Buffer = Buffers.find(F.Name);
               Buffer != Buffers.end()) {
      // In a shared record, preserve the original member alignment.
      const auto At = Semicolon - F.Name.size();
      const auto From = Frame.KeepStorage ? TypeStart : Start + Indent;
      const auto Prefix =
          Frame.KeepStorage ? Align.with(F.Type) : ArrayAlignment;
      Frame.Edits.push_back({From, At, Prefix + "uint8_t "});
      Frame.Edits.push_back({Semicolon, Semicolon + 1,
                             "[" + std::to_string(Buffer->second) + "];"});
      removeLine(Fields[++I].Row);
    } else if (Frame.KeepStorage) {
      if (const auto A = Gap ? GapAlignment(I) : 0) {
        MovedAlignment |= A == ObjectAlignment;
        removeLine(Row);
        const auto Next = Fields[++I].Row;
        const auto Spaces = Code[Next].substr(
            0, Code[Next].size() - leftTrim(Code[Next]).size());
        const size_t At = Code.Starts[Next];
        Frame.Edits.push_back(
            {At, At + Spaces.size(),
             std::string(Spaces) + Align.with(std::to_string(A))});
        continue;
      }
      if (Gap && I) {
        Frame.Edits.push_back({Start - 1, TypeStart, "  ", true});
      } else if (Automatic && !F.Gap) {
        // The storage must stay together. Unlike locals, members may
        // never be sorted by type: join only an uninterrupted run.
        RunType = plainMemberType(F, Decl, Body);
        const auto Name = TypeStart + RunType.size() + 1;
        const auto Joined = Columns + 2 + Semicolon - Name;
        if (!RunType.empty() && Previous == RunType &&
            Joined <= limits::reading::kStackDeclarationColumns) {
          Frame.Edits.push_back({Start - 2, Name, ", ", true});
          Columns = Joined;
        } else {
          Columns = Code[Row].size();
        }
      }
      continue;
    } else if (ElementBytes) {
      const auto At = TypeStart + Decl.find(' ') + 1;
      Frame.Edits.push_back(
          {Start + Indent, At,
           "uint" + std::to_string(ElementBytes * 8) + "_t "});
      Frame.Edits.push_back(
          {At + F.Name.size(), Semicolon + 1,
           "[" + std::to_string(*Offset / ElementBytes) + "];"});
    } else {
      Frame.Edits.push_back(
          {Start + Indent, TypeStart, Address ? ArrayAlignment : ""});
    }
    HasMember = true;
  }
  if (!HasMember)
    return std::nullopt;
  if (MovedAlignment ||
      (Frame.KeepStorage && ArrayAlignment != Align.Spelling)) {
    const auto At = Code.Starts[First] + Indent;
    Frame.Edits.push_back(
        {At, At + Align.Spelling.size(), MovedAlignment ? "" : ArrayAlignment});
  } else if (!Frame.KeepStorage) {
    removeLine(First);
    removeLine(Last);
  }
  return Frame;
}

bool orderEdits(StackLayout &Frame, size_t Size) {
  std::sort(Frame.Edits.begin(), Frame.Edits.end(),
            [](const auto &A, const auto &B) { return A.Begin < B.Begin; });
  size_t Last = 0;
  for (const auto &E : Frame.Edits) {
    if (E.Begin < Last || E.Begin > E.End || E.End > Size)
      return false;
    Last = E.End;
  }
  return !Frame.Edits.empty();
}

template <typename Visitor>
bool visitFrames(Text Source, const StackProof &Proof, Visitor Visit) {
  const bool Arrays = Source.find(") uint8_t stack_storage[") != Text::npos ||
                      Source.find(") uint8_t frame") != Text::npos;
  if (!Arrays && Source.find("} stack_storage;") == Text::npos &&
      Source.find("} frame") == Text::npos)
    return true;
  Lines Code(Source);
  Tokens Lex(Source);
  Scope Body;
  size_t Depth = 0, Function = 0, Open = 0, Candidates = 0;
  bool ProofUsed = false;
  Token T;
  while (Lex.next(T)) {
    const auto Name = T.text(Source);
    if (Name == "{") {
      if (Depth++ == 0)
        Function = T.Begin;
      else if (Depth == 2)
        Open = T.Begin;
    } else if (Name == "}") {
      if (!Depth)
        return false;
      if (--Depth == 1) {
        const auto Tail = Source.substr(T.Begin);
        if (Tail.starts_with("} stack_storage;") ||
            Tail.starts_with("} frame")) {
          Body.Header = Open;
          Body.Close = T.Begin;
          Body.Record = true;
          ++Candidates;
        }
      }
      if (!Depth) {
        if (Proof.Bytes && Candidates) {
          // Even an unrecognised frame in another body makes the owner
          // of single-function evidence ambiguous.
          if (ProofUsed || Candidates != 1)
            return false;
          ProofUsed = true;
        }
        if (Candidates == 1) {
          auto Plan =
              Body.Record ? record(Code, Body, Proof) : byteArray(Code, Body);
          if (Plan && orderEdits(*Plan, Source.size()))
            Visit(std::move(*Plan));
        }
        Candidates = 0;
        Body.Names.clear();
      }
    } else if (Name == ";") {
      if (!Depth)
        Body.endDeclaration(Source);
    } else {
      Body.Names.push_back(T);
      if (Arrays && Depth == 1 && storageName(Name) &&
          Source.substr(T.End).starts_with('[') &&
          Source.substr(0, T.Begin).ends_with(") uint8_t ")) {
        Body.Header = Function;
        Body.Close = T.Begin;
        Body.Record = false;
        ++Candidates;
      }
    }
  }
  return Depth == 0 && Lex.complete();
}
} // namespace

bool isStackDeclaration(Text First, Text Last) {
  return declaration(First, Last).has_value();
}

std::optional<StackLayout> stackLayout(Text Source, const StackProof &Proof) {
  int64_t Previous = 0;
  for (const auto &Fill : Proof.Zeros) {
    if (Fill.Begin < Previous || Fill.End <= Fill.Begin ||
        uint64_t(Fill.End) > Source.size())
      return std::nullopt;
    Previous = Fill.End;
  }
  std::optional<StackLayout> Result;
  bool Multiple = false;
  if (!visitFrames(Source, Proof,
                   [&](StackLayout Layout) {
                     Multiple |= Result.has_value();
                     Result = std::move(Layout);
                   }) ||
      Multiple)
    return std::nullopt;
  return Result;
}

std::optional<std::string> compactStacks(Text Source, const StackProof &Proof) {
  std::string Result;
  size_t Copied = 0;
  auto Apply = [&](const StackLayout &Layout) {
    for (const auto &Edit : Layout.Edits) {
      Result.append(Source.substr(Copied, Edit.Begin - Copied));
      Result.append(Edit.Text);
      Copied = Edit.End;
    }
  };
  // Never apply a single function's evidence to another function in
  // the same translation unit, even when the declarations happen to match.
  if (Proof.Bytes) {
    if (auto Layout = stackLayout(Source, Proof))
      Apply(*Layout);
  } else if (!visitFrames(Source, {}, Apply)) {
    return std::nullopt;
  }
  if (!Copied)
    return std::nullopt;
  Result.append(Source.substr(Copied));
  return Result;
}

std::optional<std::string>
nameStackOffsets(Text Source, const std::vector<StackSlotName> &Slots) {
  struct Candidate {
    std::string Name;
    size_t Body = Text::npos;
    bool Rejected = false;
    int64_t GuardBytes = 0;
  };
  std::map<Text, Candidate> Names;
  for (const auto &Slot : Slots) {
    Text Hex = Slot.Name;
    const bool Below = Slot.Offset < 0;
    if (!take(Hex, Below ? "var_m" : "var_") || Hex.empty() ||
        (Hex.size() > 1 && Hex.front() == '0') ||
        Hex.find_first_not_of("0123456789ABCDEF") != Text::npos)
      continue;
    uint64_t Bytes = 0;
    const auto Parsed =
        std::from_chars(Hex.data(), Hex.data() + Hex.size(), Bytes, 16);
    const auto At = static_cast<uint64_t>(Slot.Offset);
    if (Parsed.ec != std::errc{} || Bytes != (Below ? 0 - At : At))
      continue;
    auto [It, Unique] = Names.try_emplace(
        Slot.Name, Candidate{(Slot.GuardBytes && Below ? "stack_guard_m"
                              : Below                  ? "local_"
                                                       : "entry_") +
                                 std::string(Hex),
                             Text::npos, false, Slot.GuardBytes});
    if (!Unique)
      It->second.Rejected = true;
  }
  if (Names.empty())
    return std::nullopt;

  // Check the entire unit for a collision. A generated-looking field or
  // helper in the prelude need not be the slot named in this function.
  std::set<Text> Taken;
  std::vector<std::pair<Token, const Candidate *>> Uses;
  Lines Code(Source);
  Tokens Lex(Source);
  size_t Depth = 0, Body = Text::npos;
  Token T;
  Text Previous;
  while (Lex.next(T, true)) {
    const Text Name = T.text(Source);
    if (Name == "{") {
      if (Depth == 0)
        Body = Previous == ")" ? T.Begin : Text::npos;
      ++Depth;
    } else if (Name == "}") {
      if (!Depth)
        return std::nullopt;
      --Depth;
      if (Depth == 0)
        Body = Text::npos;
    } else if (Name.starts_with("local_") || Name.starts_with("entry_") ||
               Name.starts_with("stack_guard_m")) {
      Taken.insert(Name);
    } else if (Name.starts_with("var_")) {
      auto It = Names.find(Name);
      if (It != Names.end() && !It->second.Rejected) {
        auto &C = It->second;
        if (Body == Text::npos || Previous == "." || Previous == "->") {
          C.Rejected = true;
        } else if (Previous == "stat" && Depth == 1 &&
                   leftTrim(Code[Code.row(T.Begin)]) ==
                       "struct stat " + std::string(Name) + ";") {
          if (C.GuardBytes || C.Body != Text::npos)
            C.Rejected = true;
          C.Body = Body;
        } else if (scalarBytes(Previous)) {
          const auto Row = Code.row(T.Begin);
          const auto F = readField(Code[Row], Row, 0);
          if (Depth != 1 || C.Body != Text::npos || !F || !F->Bytes ||
              F->Name.data() != Name.data() ||
              (C.GuardBytes &&
               (F->Array || F->Bytes != static_cast<uint64_t>(C.GuardBytes))))
            C.Rejected = true;
          C.Body = Body;
        } else if (C.Body != Body) {
          C.Rejected = true;
        }
        Uses.emplace_back(T, &C);
      }
    }
    Previous = Name;
  }
  if (Depth || !Lex.complete())
    return std::nullopt;
  std::string Result;
  size_t Copied = 0;
  for (const auto &[Use, C] : Uses) {
    if (C->Rejected || Taken.contains(C->Name))
      continue;
    Result.append(Source.substr(Copied, Use.Begin - Copied));
    Result.append(C->Name);
    Copied = Use.End;
  }
  if (!Copied)
    return std::nullopt;
  Result.append(Source.substr(Copied));
  return Result;
}
} // namespace neverd::reading

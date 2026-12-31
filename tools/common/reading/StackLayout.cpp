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
  bool next(Token &T) {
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
      } else if (C != '{' && C != '}' && C != ';') {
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
bool borrowedMember(const FrameAddress &A, const StackProof &Proof) {
  if (!Proof.Whole || Proof.Alignment <= 0 || A.Member->Gap ||
      A.Offset != A.Member->Offset || A.Offset % Proof.Alignment)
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
  size_t Begin, Member, End;
  size_t ZeroEnd = 0; // Exclusive field index, zero if not a proved fill.
};

// Decode only a complete, standalone intrinsic statement in this exact
// render. A matching name or a source-looking call is never evidence.
size_t zeroEnd(const Lines &Code, const RecordUse &Use,
               std::span<const Field> Known, const StackProof &Proof,
               size_t Indent) {
  if (Proof.Zeros.empty() || Use.Field >= Known.size() ||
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
      Known[Use.Field].Offset != uint64_t(At->Offset) ||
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

  size_t Next = Use.Field;
  for (uint64_t Remaining = Count; Remaining;) {
    if (Next >= Known.size())
      return 0;
    const auto &F = Known[Next++];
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
  Frame.Edits.push_back({Use.End, End, std::move(Text)});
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

// For a proved %d or %i operand LLVMC can still print the Win64 carrier,
// not the promoted int read by the formatter. Keep the operand token.
void signedDecimal(Text Line, size_t Start, StackLayout &Frame) {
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

bool calls(Text Before, Text Callee) {
  return Before.ends_with(Callee) &&
         (Before.size() == Callee.size() ||
          !word(Before[Before.size() - Callee.size() - 1]));
}

bool borrowedUses(const Lines &Code, std::span<const RecordUse> Uses,
                  std::span<const Text> Roles, std::span<const Field> Fields,
                  size_t Indent, StackLayout &Frame) {
  Text Expected;
  size_t Argument = 0;
  for (const auto &U : Uses) {
    const auto Role = Roles[U.Field];
    const auto Start = Code.Starts[U.Row];
    const auto Line = Code[U.Row];
    auto Before = Line.substr(0, U.Begin - Start);
    auto After = Line.substr(U.End - Start);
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
    if (Role == "unicode") {
      if (!Expected.empty() || !After.starts_with(", "))
        return false;
      if (calls(Before, "RtlInitUnicodeString("))
        Expected = "wide";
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
      signedDecimal(Line, Start, Frame);
    } else {
      // The descriptor and its borrowed buffer/output must be the two
      // complete arguments of this call, not two independent cast matches.
      if (Expected != (Pointer ? "handle" : "wide") ||
          Start + Before.size() != Argument || !After.starts_with(')'))
        return false;
      Expected = {};
    }
    Frame.Edits[U.Edit] = {Start + Before.size(), U.Member, Pointer ? "&" : ""};
  }
  return Expected.empty();
}

// Every projected type and start must have a counterpart in the complete
// record. A named tail is storage: join it only when the proof covers every
// byte and nothing independently observes that member.
std::optional<StackLayout>
objectLocals(const Lines &Code, const Scope &Body, const Declaration &Header,
             std::span<const Field> Fields, std::span<const RecordUse> Uses,
             size_t Known, const StackProof &Proof, StackLayout Frame) {
  const auto &Parts = Proof.Objects;
  if (Parts.size() < 2 || Parts.size() > Fields.size() ||
      Parts.front().Offset || Proof.Bytes <= 0)
    return std::nullopt;
  const auto Indent = Header.Indent;
  const auto Remove = [&](size_t Row) {
    Frame.Edits.push_back({Code.Starts[Row], Code.Starts[Row + 1], {}, true});
  };
  std::vector<Text> Roles(Fields.size());
  size_t I = 0;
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

  if (!borrowedUses(Code, Uses, Roles, Fields, Indent, Frame))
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
  std::vector<RecordUse> References;
  bool Jumps = false;
  bool FrameTaken = false;
  bool Unbounded = false;
  bool KnownAlignment = true;
  bool BareBuffer =
      Fields.size() == 1 && Fields.front().Array && !Fields.front().Gap;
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
      const auto At = frameAddress(Code[Row], T.Begin - Start, Frame.Storage,
                                   std::span(Fields).first(Known));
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
        KnownAlignment &=
            Access.has_value() || (At && borrowedMember(*At, Proof));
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
    Exposures += Before.find('&') != Text::npos ||
                 (Fields[It->second].Array && !After.starts_with('['));
    if (BareBuffer || Buffers.contains(Member) || !Views.Elements.empty()) {
      // In (uintptr_t)(&member + n) the addition still depends on the
      // original pointer's stride. Only the final result is erased.
      const bool Erased =
          (Prefix.ends_with("(uintptr_t)(&") && After.starts_with(')')) ||
          Prefix.ends_with("(uintptr_t)&") || Prefix.ends_with("(void *)&") ||
          Prefix.ends_with("(const void *)&");
      if (!Erased || After.empty() ||
          Text(",);").find(After.front()) == Text::npos) {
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
  const bool Exact = Automatic && !Unbounded && !References.empty() &&
                     References.size() == Frame.Edits.size() &&
                     Proof.Bytes > 0 &&
                     (!Offset || *Offset == uint64_t(Proof.Bytes));
  // A verified whole-field fill is not an address escape. If it was
  // the only reason to keep scalar fields together, ordinary local
  // projection can proceed. Other borrows keep their independent gates.
  size_t Fills = 0;
  if (Exact && !Proof.Zeros.empty()) {
    for (auto &Use : References) {
      Use.ZeroEnd =
          zeroEnd(Code, Use, std::span(Fields).first(Known), Proof, Indent);
      Fills += Use.ZeroEnd != 0;
    }
    if (Fills)
      Views.Elements.clear();
  }
  const bool Address = Fills != Exposures;
  if (Exact && !Jumps && !Proof.Objects.empty())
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
  Frame.KeepStorage =
      !Shared && (Unbounded || (Address && Fields.size() > 1 && !SingleBuffer));
  const bool Split =
      Shared && Views.project(Frame, Fields, *Offset, Align.Bytes, Proof);
  const bool Whole = Proof.Whole && Automatic && Offset &&
                     Proof.Bytes == int64_t(*Offset) && KnownAlignment;
  std::string ArrayAlignment(Align.Spelling);
  unsigned ElementBytes = 0;
  if ((Split || Whole) && Proof.Alignment > 0 &&
      Proof.Alignment <= Align.Bytes &&
      std::has_single_bit(uint64_t(Proof.Alignment))) {
    unsigned Natural = Fields.front().Bytes;
    if (Frame.KeepStorage) {
      Natural = 1;
      for (const auto &F : Fields)
        if (!F.Type.empty())
          Natural = std::max(Natural, F.Bytes);
    } else if (!Shared && (Fields.front().Array || SingleBuffer)) {
      Natural = 1;
      // Re-spell only an entire byte run whose every use loses the
      // pointer type immediately. No indexing, sizeof or pointer stride
      // may change. Never infer an element type from a transfer length.
      if (BareBuffer && Address && Proof.ElementBytes == Proof.Alignment &&
          Proof.ElementBytes > 1 && Proof.ElementBytes <= 8 &&
          *Offset % Proof.ElementBytes == 0)
        Natural = ElementBytes = unsigned(Proof.ElementBytes);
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

  // Aligning the object does not round its size. Aligning a member
  // rounds the whole record, so use only an alignment that divides
  // the known extent. A smaller one leaves the object qualifier in place.
  unsigned MemberAlignment =
      Frame.KeepStorage && Extent && !Unbounded ? Align.Bytes : 0;
  while (MemberAlignment && *Extent % MemberAlignment)
    MemberAlignment /= 2;
  const auto ReplacesGap = [&](size_t I) {
    if (!MemberAlignment || I + 1 == Fields.size() ||
        Fields[I].Bytes >= MemberAlignment)
      return false;
    const auto &Next = Fields[I + 1];
    return !Next.Array && Next.Bytes <= MemberAlignment &&
           Next.Offset % MemberAlignment == 0 && !Buffers.contains(Next.Name);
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
        (Gap || (Shared && Unused && F.Array) ||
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
      if (Gap && ReplacesGap(I)) {
        MovedAlignment = MemberAlignment == Align.Bytes;
        removeLine(Row);
        const auto Next = Fields[++I].Row;
        const auto Spaces = Code[Next].substr(
            0, Code[Next].size() - leftTrim(Code[Next]).size());
        const size_t At = Code.Starts[Next];
        Frame.Edits.push_back({At, At + Spaces.size(),
                               std::string(Spaces) + Align.with(std::to_string(
                                                         MemberAlignment))});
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
           "[" + std::to_string(F.Bytes / ElementBytes) + "];"});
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
} // namespace neverd::reading

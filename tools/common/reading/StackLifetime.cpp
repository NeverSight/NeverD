//===- StackLifetime.cpp - Proven changes of stack object lifetime --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Render a verified early 32-bit borrow and a later whole-word borrow
/// without aliasing two incompatible C lvalues. The same all-or-nothing
/// projection handles scalar and already-typed records in both C writers.
//===----------------------------------------------------------------------===//

#include "StackLayoutDetail.h"

#include "neverd/ir/med/SourceFrameObject.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace neverd::reading::stack {
using ObjectKind = SourceFrameObject::Kind;

bool hasLifetimes(const StackProof &Proof) {
  return std::any_of(
      Proof.Objects.begin(), Proof.Objects.end(), [](const auto &P) {
        return P.Kind == frameObjectKind(ObjectKind::GuardedSize);
      });
}

// Two-phase locals have a stronger contract than independent borrowed
// buffers. First reconstruct the actual natural Win64 offsets (including
// implicit padding), without changing what the ordinary reader considers
// known. Never infer a displacement from an identifier.
std::vector<Field> lifetimeLayout(const Lines &Code, const Scope &Body,
                                  const StackProof &Proof,
                                  const std::vector<Field> &Fields) {
  using K = ObjectKind;
  if (!Body.Lifetimes || Proof.Bytes <= 0)
    return {};
  auto Placed = Fields;
  uint64_t Offset = 0;
  for (auto &F : Placed) {
    if (!F.Bytes) {
      const auto Name = plainMemberType(F, leftTrim(Code[F.Row]), Body);
      for (const auto Role :
           {K::LargeInteger, K::ObjectAttributes, K::UnicodeString})
        if (Name == win64::recordName(Role))
          F.Bytes = win64::borrowBytes(Role);
      if (!F.Bytes)
        return {};
    }
    const unsigned Align = F.Array ? 1 : std::min(F.Bytes, 8u);
    F.Offset = (Offset + Align - 1) & ~uint64_t(Align - 1);
    Offset = F.Offset + F.Bytes;
    if (Offset > uint64_t(Proof.Bytes))
      return {};
  }
  if (Offset != uint64_t(Proof.Bytes) || Offset % 8)
    return {};
  return Placed;
}

namespace {
class LifetimeLocals {
  using K = ObjectKind;
  using Attribute = win64::AttributeField;
  struct Part {
    K Type;
    Text Name;
    bool Borrowed = false;
    unsigned Members = 0;
    // An existing value can become the addressable early half only if
    // all its previous uses are plain copies before the first in/out call.
    Text High = {};
    bool HighBorrowed = false;
    bool Tested = false;
    bool LowWritten = false;
  };
  struct Carrier {
    size_t Declaration = 0, Definition = 0;
    size_t Copies = 0;
  };
  const Lines &Code;
  const Scope &Body;
  const StackProof &Proof;
  std::span<const Field> Fields;
  size_t Indent;
  StackLayout Frame;
  std::vector<Part> Parts;
  std::vector<size_t> Owner;
  std::map<Text, Carrier> Carriers;
  std::set<size_t> Copies;
  struct Argument {
    size_t End;
    K Type;
  };
  std::map<size_t, Argument> Arguments;
  std::map<Text, Text> Scalars;
  // A member suffix and the closing cast of its enclosing assignment can
  // both belong immediately before the same semicolon. Compose them once.
  std::map<size_t, std::string> Insertions;

  // Only ordinary, single-name declarations authorize omitting a cast.
  // Keep a cast for expressions, duplicate names, and unknown widths.
  void scalars() {
    for (size_t I = 1; I < Body.Names.size(); ++I) {
      const auto &Type = Body.Names[I - 1], &Name = Body.Names[I];
      const auto T = Type.text(Code.Source);
      if (!scalarBytes(T) || Name.Begin != Type.End + 1 ||
          Code.Source[Type.End] != ' ' ||
          !Code.Source.substr(Name.End).starts_with(';'))
        continue;
      const auto N = Name.text(Code.Source);
      const auto [It, Added] = Scalars.emplace(N, T);
      if (!Added)
        It->second = {};
    }
  }
  bool unsignedWord(Text Value) const {
    const auto It = Scalars.find(Value);
    return It != Scalars.end() && It->second == "uint32_t";
  }
  size_t Descriptor = 0;

  void remove(size_t Row) {
    Frame.Edits.push_back({Code.Starts[Row], Code.Starts[Row + 1], {}, true});
  }

  bool declare(const Field &F, K Kind) {
    const auto Decl = leftTrim(Code[F.Row]);
    const auto Type = plainMemberType(F, Decl, Body);
    const auto Start = Code.Starts[F.Row];
    const auto End = Code.Starts[F.Row + 1] - 1;
    const size_t Name = End - Decl.size() + Decl.find(' ') + 1;
    const auto Record = win64::recordName(Kind);
    const bool Scalar = !F.Type.empty();
    if (!Record.empty() && (!Body.RecordTypes.contains(Record) ||
                            !Body.DefinedRecords.contains(Record)))
      return false;
    std::string New;
    switch (Kind) {
    case K::GuardedSize:
      if (Type != "uint32_t" && Type != "uint64_t")
        return false;
      New = "uint64_t ";
      break;
    case K::ULong:
      if (!Scalar || (F.Bytes != 4 && Type != "uint64_t"))
        return false;
      New = "unsigned long ";
      break;
    case K::Pointer:
      if (!Scalar || F.Bytes != 8)
        return false;
      New = "void *";
      break;
    case K::Word:
      if (F.Bytes != 8 || (Type != "uint64_t" && !F.Array))
        return false;
      New = "uint64_t ";
      if (F.Array)
        Frame.Edits.push_back({Name + F.Name.size(), End, ";"});
      break;
    case K::LargeInteger:
    case K::ObjectAttributes:
    case K::UnicodeString:
      if (Type != Record && !(Kind == K::LargeInteger && Type == "uint64_t") &&
          !(Kind == K::ObjectAttributes && Type == "uint32_t"))
        return false;
      New = std::string(Record) + " ";
      break;
    case K::Unobserved:
      if (!F.Array || !Frame.Uses.at(F.Name).empty())
        return false;
      if (F.Gap) {
        remove(F.Row);
        return true;
      }
      New = "uint8_t ";
      break;
    default:
      return false;
    }
    Frame.Edits.push_back({Start + Indent, Name, std::move(New)});
    return true;
  }

  // Each declaration is either one complete object, the early high
  // half, or an exact member of a record consumed as one object.
  bool declarations() {
    size_t I = 0;
    const auto &Objects = Proof.Objects;
    for (size_t P = 0; P < Objects.size(); ++P) {
      const auto &[At, Role] = Objects[P];
      const auto End =
          P + 1 < Objects.size() ? Objects[P + 1].Offset : Proof.Bytes;
      if (I == Fields.size() || At < 0 || End <= At || End > Proof.Bytes ||
          Fields[I].Offset != uint64_t(At))
        return false;
      const auto &F = Fields[I];
      K Kind = K::Unobserved;
      for (auto Candidate :
           {K::GuardedSize, K::ULong, K::Pointer, K::Word, K::LargeInteger,
            K::UnicodeString, K::ObjectAttributes})
        if (Role == frameObjectKind(Candidate))
          Kind = Candidate;
      const auto Bytes =
          Kind == K::Unobserved ? F.Bytes : win64::borrowBytes(Kind);
      if (frameObjectKind(Kind) != Role ||
          (Kind != K::Unobserved && (F.Gap || At % std::min(Bytes, 8u))) ||
          (End - At != Bytes && !(Kind == K::ULong && End - At == 8)) ||
          !declare(F, Kind))
        return false;
      Owner.push_back(P);
      Parts.push_back({Kind, F.Name});
      ++I;
      // A writer can make natural padding explicit. Only an unused,
      // generated gap ending exactly at the next proven boundary is
      // padding. A named byte array is a different declaration.
      const auto PaddingBefore = [&](uint64_t Next) {
        if (I < Fields.size() && Fields[I].Gap &&
            Fields[I].Offset + Fields[I].Bytes == Next &&
            Frame.Uses.at(Fields[I].Name).empty()) {
          Owner.push_back(P);
          remove(Fields[I++].Row);
        }
      };
      if (Kind == K::GuardedSize && F.Bytes == 4) {
        if (I == Fields.size() || Fields[I].Offset != F.Offset + 4 ||
            Fields[I].Bytes != 4 || Fields[I].Type.empty())
          return false;
        Owner.push_back(P);
        remove(Fields[I++].Row);
      } else if (Kind == K::ObjectAttributes && F.Bytes == 4) {
        for (const auto &M : win64::kAttributeFields) {
          if (!M.Offset)
            continue;
          PaddingBefore(F.Offset + M.Offset);
          if (I == Fields.size() || Fields[I].Offset != F.Offset + M.Offset ||
              Fields[I].Bytes != M.bytes() || Fields[I].Type.empty() ||
              Frame.Uses.at(Fields[I].Name).empty())
            return false;
          Owner.push_back(P);
          remove(Fields[I++].Row);
        }
      } else if (F.Bytes > uint64_t(End - At)) {
        return false;
      } else if (Kind == K::ULong) {
        PaddingBefore(uint64_t(End));
      }
    }
    if (I != Fields.size())
      return false;
    remove(Code.row(Body.Header));
    remove(Code.row(Body.Close));
    return true;
  }

  // One canonical by-value copy may appear before the pointer arguments.
  // Preserve the evaluated scalar token and all eight bits of each byte.
  // No other statement expression or multi-piece copy is rewritten.
  bool largeValue(Text Value, size_t Start) {
    constexpr Text Prefix =
        "({ union _LARGE_INTEGER __neverd_record; uint64_t __neverd_piece0 = "
        "(uint64_t)(uintptr_t)(";
    constexpr Text Suffix =
        "); __builtin_memcpy((unsigned char *)&__neverd_record + 0, "
        "&__neverd_piece0, 8); __neverd_record; })";
    if (!Value.starts_with("({"))
      return true;
    if (!take(Value, Prefix) || !Value.ends_with(Suffix))
      return false;
    Value.remove_suffix(Suffix.size());
    if (Value.empty() || !letter(Value.front()) ||
        !std::all_of(Value.begin(), Value.end(), word) ||
        Value == "__neverd_record" || Value == "__neverd_piece0")
      return false;
    const auto It = Scalars.find(Value);
    if (It == Scalars.end() || scalarBytes(It->second) != 8)
      return false;
    std::string Init = "(_LARGE_INTEGER){ .QuadPart = ";
    if (It->second == "uint64_t")
      Init += "(int64_t)";
    Frame.Edits.push_back({Start, Start + Prefix.size(), std::move(Init)});
    const auto End = Start + Prefix.size() + Value.size();
    Frame.Edits.push_back({End, End + Suffix.size(), " }"});
    return true;
  }

  // Index entire argument spans once. Commas in type queries and the
  // temporary record copy are not argument separators. Matching a cast
  // or the last identifier before a comma is insufficient.
  bool calls() {
    size_t Previous = 0;
    for (const auto &T : Body.Names) {
      const auto *C = win64::frameConsumer(T.text(Code.Source));
      if (!C || T.Begin < Body.Close)
        continue;
      const auto Row = Code.row(T.Begin);
      const size_t Limit = Code.Starts[Row] + Code[Row].size();
      if (T.Begin < Previous || T.End == Limit || Code.Source[T.End] != '(' ||
          Code.Source.substr(0, T.Begin).ends_with('.') ||
          Code.Source.substr(0, T.Begin).ends_with("->"))
        return false;
      const auto Tail = Code.Source.substr(T.End, Limit - T.End);
      Tokens Scan(Tail);
      unsigned Depth = 0, Index = 0;
      size_t Begin = 1;
      Token Tok;
      while (Scan.next(Tok, true)) {
        const char Ch = Tail[Tok.Begin];
        if (Ch == '(') {
          ++Depth;
          continue;
        }
        if (Depth == 1 && (Ch == ',' || Ch == ')')) {
          if (Tok.Begin <= Begin || Index >= C->Arity)
            return false;
          const auto At = T.End + Begin;
          if (const auto *Role = C->argument(Index))
            Arguments.emplace(At, Argument{T.End + Tok.Begin, Role->Type});
          else if (Index == C->LargeValue &&
                   !largeValue(Tail.substr(Begin, Tok.Begin - Begin), At))
            return false;
          ++Index;
          Begin = Tok.End + 1;
          if (Ch == ',' && (Tok.End == Tail.size() || Tail[Tok.End] != ' '))
            return false;
        }
        if (Ch == ')' && !--Depth) {
          Previous = T.End + Tok.End;
          break;
        }
      }
      if (Depth || Index != C->Arity)
        return false;
    }
    return true;
  }

  static bool pointerCast(Text S, K Kind) {
    // Win64 ULONG is unsigned long, not necessarily uint32_t. Match the
    // writer's ABI choice, not a same-width but incompatible pointer.
    constexpr Text ULong =
        "(__typeof__(__builtin_choose_expr(sizeof(unsigned long) == 4, "
        "(unsigned long)0, (uint32_t)0))*)";
    constexpr Text Size =
        "(__typeof__(__builtin_choose_expr(sizeof(unsigned long long) == 8, "
        "(unsigned long long)0, (uint64_t)0)) *)";
    if (S.empty())
      return true;
    switch (Kind) {
    case K::GuardedSize:
      take(S, "(void*)(uintptr_t)");
      return S == Size || S == "(uint64_t *)";
    case K::ULong:
      return S == ULong || S == "(unsigned long *)";
    case K::Pointer:
      return S == "(void **)";
    case K::LargeInteger:
      return S == "(union _LARGE_INTEGER *)" || S == "(_LARGE_INTEGER*)";
    case K::UnicodeString:
      return S == "(struct _UNICODE_STRING *)";
    case K::ObjectAttributes:
      return S == "(struct _OBJECT_ATTRIBUTES *)";
    default:
      return false;
    }
  }

  // Keep the original identifier as its own selectable token, even
  // when a former scalar becomes a named member of a larger record.
  void spell(const RecordUse &U, size_t Begin, size_t End, Text Name,
             std::string Prefix = {}, std::string Suffix = {}) {
    if (!U.Member) {
      Frame.Edits[U.Edit] = {Begin, End, Prefix + std::string(Name) + Suffix};
      return;
    }
    Frame.Edits[U.Edit] = {Begin, U.Member, std::move(Prefix)};
    if (Fields[U.Field].Name != Name)
      Frame.Edits.push_back({U.Member, U.End, std::string(Name)});
    if (U.End != End)
      Frame.Edits.push_back({U.End, End, std::move(Suffix)});
    else if (!Suffix.empty())
      Insertions[End].insert(0, Suffix);
  }

  bool address(const RecordUse &U, Part &P, bool High, size_t Start,
               size_t End) {
    auto It = Arguments.upper_bound(Start);
    if (It == Arguments.begin())
      return false;
    const auto &[Begin, Arg] = *--It;
    const auto Type = High ? K::ULong : P.Type;
    bool &Seen = High ? P.HighBorrowed : P.Borrowed;
    if (Seen || Arg.Type != Type || End > Arg.End || (High && P.High.empty()) ||
        (Type == K::GuardedSize && (!P.Tested || !P.LowWritten)))
      return false;
    Text Cast = Code.Source.substr(Begin, Start - Begin);
    if (U.Member) {
      if (!Cast.ends_with('&'))
        return false;
      Cast.remove_suffix(1);
    }
    constexpr Text Erased = "(uintptr_t)(";
    if (Cast.ends_with(Erased)) {
      if (Code.Source.substr(End, Arg.End - End) != ")")
        return false;
      Cast.remove_suffix(Erased.size());
    } else if (Arg.End != End) {
      return false;
    }
    if (!pointerCast(Cast, Type))
      return false;
    Seen = true;
    spell(U, Begin, Arg.End, High ? P.High : P.Name, "&");
    return true;
  }

  // Require a single straight-line definition, followed solely by the
  // matched 32-bit copies. A use of the original value after the call,
  // including another argument or an address escape, prevents reuse.
  bool carriers() {
    for (auto &P : Parts) {
      if (P.Type != K::Unobserved && Frame.Uses.at(P.Name).empty())
        return false;
      if (P.Type == K::GuardedSize) {
        if (!P.Borrowed || !P.Tested || P.High.empty() ||
            !Carriers.emplace(P.High, Carrier{}).second)
          return false;
      } else if (P.Type == K::ObjectAttributes) {
        if (!P.Borrowed ||
            P.Members != (1u << win64::kAttributeFields.size()) - 1)
          return false;
      } else if (P.Type != K::Word && P.Type != K::Unobserved && !P.Borrowed) {
        return false;
      }
    }
    for (const auto &T : Body.Names) {
      const auto Name = T.text(Code.Source);
      const auto It = Carriers.find(Name);
      if (It == Carriers.end())
        continue;
      auto &C = It->second;
      const auto Row = Code.row(T.Begin);
      auto Before = leftTrim(Code[Row].substr(0, T.Begin - Code.Starts[Row]));
      auto After = Code[Row].substr(T.End - Code.Starts[Row]);
      if (!C.Declaration) {
        if ((Before != "int64_t " && Before != "uint32_t " &&
             Before != "uint64_t ") ||
            After != ";")
          return false;
        C.Declaration = Row;
        Frame.Edits.push_back(
            {T.Begin - Before.size(), T.Begin, "unsigned long "});
      } else if (!C.Definition) {
        if (!Before.empty() || !After.starts_with(" = *(uint32_t *)") ||
            !After.ends_with(';'))
          return false;
        C.Definition = Row;
      } else {
        if (Row != C.Definition + 1 + C.Copies || After != ";" ||
            !Copies.contains(T.Begin))
          return false;
        ++C.Copies;
      }
      if (C.Definition)
        note(Name, Row);
    }
    for (const auto &[Name, C] : Carriers)
      if (!C.Definition || !C.Copies)
        return false;
    return true;
  }

  // References to a reconstructed record include its former scalar members.
  void note(Text Name, size_t Row) {
    auto &Rows = Frame.Uses[Name];
    const auto It = std::lower_bound(Rows.begin(), Rows.end(), int(Row));
    if (It == Rows.end() || *It != int(Row))
      Rows.insert(It, int(Row));
  }

  bool attribute(const RecordUse &U, Part &P, unsigned Delta, Text Before,
                 Text After) {
    if (!U.Member || P.Borrowed)
      return false;
    if (U.Nested) {
      const auto &Fill = *U.Nested;
      if (Fill.Offset < int64_t(Fields[U.Field].Offset))
        return false;
      auto Offset = uint64_t(Fill.Offset) - Fields[U.Field].Offset;
      for (const auto &Name : Fill.Pointers) {
        const auto I = Offset / 8;
        if (I >= win64::kAttributeFields.size())
          return false;
        const auto &M = win64::kAttributeFields[I];
        if (Offset != M.Offset || Name != M.Name ||
            M.Type != Attribute::Pointer || (P.Members & (1u << I)))
          return false;
        P.Members |= 1u << I;
        Offset += 8;
      }
      expandZero(Code, U, Fields, Indent, Frame);
      return true;
    }
    if (!leftTrim(Before).empty())
      return false;
    const bool Typed = Fields[U.Field].Type.empty();
    if (Typed && !take(After, "."))
      return false;
    for (const auto &M : win64::kAttributeFields) {
      if (Typed ? !take(After, M.Name) : Delta != M.Offset)
        continue;
      const unsigned Bit = 1u << (M.Offset / 8);
      if ((P.Members & Bit) || !take(After, " = ") || !After.ends_with(';'))
        return false;
      P.Members |= Bit;
      if (M.Type == Attribute::Descriptor)
        Descriptor = Code.Starts[U.Row] + Code[U.Row].size() - After.size();
      else if (M.Type == Attribute::Pointer && After != "0;" &&
               After != "(void*)(uintptr_t)(0);")
        return false;
      if (Typed)
        spell(U, U.Begin, U.End, P.Name);
      else if (M.Offset)
        spell(U, U.Begin, U.End, M.Name, std::string(P.Name) + ".");
      else
        spell(U, U.Begin, U.End, P.Name, {}, "." + std::string(M.Name));
      return true;
    }
    return false;
  }

  bool descriptor(const RecordUse &U, const Part &P, Text After) {
    if (!U.Member || P.Type != K::UnicodeString || !P.Borrowed ||
        Descriptor > U.Begin || Descriptor < Code.Starts[U.Row])
      return false;
    const auto Before = Code.Source.substr(Descriptor, U.Begin - Descriptor);
    if (!((Before == "(uintptr_t)&" || Before == "&") && After == ";") &&
        !(Before == "(_UNICODE_STRING*)(uintptr_t)((uint64_t)(uintptr_t)(&" &&
          After == "));"))
      return false;
    spell(U, Descriptor, Code.Starts[U.Row] + Code[U.Row].size() - 1, P.Name,
          "&");
    Descriptor = 0;
    return true;
  }

  // Preserve the low 32 bits on *each* write, not just at the final
  // address. A signed load or a 64-bit difference may have nonzero top bits.
  void wrapRHS(const RecordUse &U, size_t End, Text Cast) {
    const size_t Stop = Code.Starts[U.Row] + Code[U.Row].size() - 1;
    Frame.Edits.push_back({End, End + 3, " = " + std::string(Cast) + "("});
    Insertions[Stop] += ')';
  }

  bool half(const RecordUse &U, Part &P, size_t Start, size_t End, bool Store) {
    const auto Line = Code[U.Row];
    const auto Base = Code.Starts[U.Row];
    if (Store) {
      const auto Value =
          Line.substr(End - Base + 3, Base + Line.size() - End - 4);
      if (Value.empty() || !letter(Value.front()) ||
          !std::all_of(Value.begin(), Value.end(), word))
        return false;
      Copies.insert(End + 3);
      if (P.Type == K::ULong) {
        if (P.Borrowed)
          return false;
        spell(U, Start, End, P.Name);
        return true;
      }
      if (!P.High.empty() || P.HighBorrowed)
        return false;
      P.High = Value;
      Frame.Edits[U.Edit] = {Base, Code.Starts[U.Row + 1], {}, true};
      return true;
    }
    if (!P.HighBorrowed || P.Tested || P.Borrowed)
      return false;
    const auto Prefix = leftTrim(Line.substr(0, Start - Base));
    const auto Suffix = Line.substr(End - Base);
    if (!(Prefix == "if (" && Suffix == " == 0) {")) {
      // LLVMC materializes the post-call load. The next condition must
      // read this exact value. MedIR, not textual nesting, proves which
      // successor alone reaches the whole-word use.
      if (!Prefix.ends_with(" = ") || Suffix != ";" ||
          U.Row + 1 >= Code.Starts.size())
        return false;
      const auto Temp = Prefix.substr(0, Prefix.size() - 3);
      auto Next = leftTrim(Code[U.Row + 1]);
      if (!unsignedWord(Temp) || !take(Next, "if (") || !take(Next, Temp) ||
          (Next != ") {" && Next != " == 0) {"))
        return false;
    }
    P.Tested = true;
    spell(U, Start, End, P.High);
    return true;
  }

  bool use(const RecordUse &U) {
    const auto &F = Fields[U.Field];
    if (F.Gap)
      return false;
    auto &P = Parts[Owner[U.Field]];
    const auto Base = Code.Starts[U.Row];
    const auto Line = Code[U.Row];
    auto Before = Line.substr(0, U.Begin - Base);
    auto After = Line.substr(U.End - Base);
    auto Delta = F.Offset - Proof.Objects[Owner[U.Field]].Offset;
    if (Descriptor)
      return descriptor(U, P, After);
    if (!U.Member) {
      const auto A = frameAddress(Line, Before.size(), Frame.Storage, Fields);
      if (!A || A->Member != &F)
        return false;
      Before = A->Before;
      After = A->After;
      Delta += A->Offset - F.Offset;
    }
    const bool High = P.Type == K::GuardedSize && Delta == 4;
    if (P.Type == K::Unobserved ||
        (Delta && !High && P.Type != K::ObjectAttributes))
      return false;
    if (High) {
      if (!P.High.empty())
        note(P.High, U.Row);
    } else if (!U.Member || F.Name != P.Name) {
      note(P.Name, U.Row);
    }
    if (U.ZeroEnd)
      return P.Type == K::ObjectAttributes && U.Nested &&
             attribute(U, P, unsigned(Delta), Before, After);

    const auto End = Base + Line.size() - After.size();
    // Normalize only the exact narrow access, not a pointer whose extent
    // could flow to an unknown consumer.
    Text Access;
    const bool Direct = U.Member && !Before.ends_with('&');
    if (!Direct) {
      auto Prefix = Before;
      if (U.Member)
        Prefix.remove_suffix(1);
      for (const auto Type :
           {Text("uint32_t"), Text("int32_t"), Text("uint64_t")}) {
        const std::string Load = "*(" + std::string(Type) + " *)";
        if (Prefix.ends_with(Load)) {
          Access = Type;
          Before = Prefix.substr(0, Prefix.size() - Load.size());
          break;
        }
      }
      if (Access.empty())
        return (!Delta || High) &&
               address(U, P, High, Base + Before.size(), End);
    }
    const auto Start = Base + Before.size();
    const bool Store = leftTrim(Before).empty();
    if (Store &&
        (After.size() <= 4 || !After.starts_with(" = ") ||
         !After.ends_with(';')) &&
        P.Type != K::ObjectAttributes && P.Type != K::LargeInteger)
      return false;
    if (!Store) {
      // A compound assignment, address, subscript or further member
      // cannot be converted to an ordinary scalar value. Typed integers
      // keep their member spelling, so validate the end of that token too.
      auto Tail = After;
      if (P.Type == K::LargeInteger && F.Type.empty() &&
          !take(Tail, ".QuadPart") && !take(Tail, ".LowPart"))
        return false;
      if (Before.ends_with("++") || Before.ends_with("--") ||
          Before.ends_with("& ") ||
          !(Tail == ";" || Tail.starts_with(')') || Tail.starts_with(" + ") ||
            Tail.starts_with(" - ") || (High && Tail == " == 0) {")))
        return false;
    }
    if (High || P.Type == K::ULong) {
      if (Direct ? F.Bytes != 4 : Access != "uint32_t")
        return false;
      return half(U, P, Start, End, Store);
    }
    switch (P.Type) {
    case K::GuardedSize:
      if (P.Borrowed || P.Tested ||
          (Direct ? F.Bytes != 4 : Access != "uint32_t"))
        return false;
      if (Store) {
        P.LowWritten = true;
        const auto Value = After.substr(3, After.size() - 4);
        if (!unsignedWord(Value))
          wrapRHS(U, End, "(uint32_t)");
        spell(U, Start, End, P.Name);
      } else {
        if (!P.LowWritten)
          return false;
        // Every reaching write is already narrowed. An explicit widening
        // of this one unsigned value is redundant; a 32-bit operation is not.
        constexpr Text Widen = "(uint64_t)";
        constexpr Text RoundTrip = "(uint64_t)((uint32_t)(";
        if (Before.ends_with(RoundTrip) && After.starts_with("))"))
          spell(U, Start - RoundTrip.size(), End + 2, P.Name);
        else if (Before.ends_with(Widen))
          spell(U, Start - Widen.size(), End, P.Name);
        else if (Before.ends_with("(uint32_t)") ||
                 (Before.ends_with("(uint32_t)(") && After.starts_with(')')))
          spell(U, Start, End, P.Name);
        else
          spell(U, Start, End, P.Name, "(uint32_t)");
      }
      return true;
    case K::Word:
      if (!Store || (Direct ? F.Array : Access != "uint64_t"))
        return false;
      spell(U, Start, End, P.Name);
      return true;
    case K::Pointer:
      if (!Direct) {
        if (Store || scalarBytes(Access) != 4 || After != ";" ||
            !(Before.ends_with(" = ") || leftTrim(Before) == "return "))
          return false;
        spell(U, Start, End, P.Name,
              Access == "uint32_t" ? "(uint32_t)(uintptr_t)"
                                   : "(int32_t)(uint32_t)(uintptr_t)");
      } else if (Store) {
        spell(U, Start, End, P.Name);
        if (After != " = 0;")
          wrapRHS(U, End, "(void *)(uintptr_t)");
      } else {
        spell(U, Start, End, P.Name,
              Before.ends_with("(uintptr_t)") ? ""
              : F.Type == "int64_t"           ? "(int64_t)(uintptr_t)"
                                              : "(uintptr_t)");
      }
      return true;
    case K::LargeInteger:
      if (F.Type.empty()) {
        if (!Direct || !(After.starts_with(".QuadPart") ||
                         (!Store && After.starts_with(".LowPart"))))
          return false;
        spell(U, Start, End, P.Name);
      } else if (!Direct) {
        if (Store || scalarBytes(Access) != 4)
          return false;
        spell(U, Start, End, P.Name, Access == "int32_t" ? "(int32_t)" : "",
              ".LowPart");
      } else if (Store) {
        if (After.size() <= 4 || !After.starts_with(" = ") ||
            !After.ends_with(';'))
          return false;
        spell(U, Start, End + 3, P.Name, {}, ".QuadPart = (int64_t)(");
        const auto Stop = Base + Line.size() - 1;
        Insertions[Stop] += ')';
      } else {
        constexpr Text Signed = "(int64_t)";
        if (Before.ends_with(Signed))
          spell(U, Start - Signed.size(), End, P.Name, {}, ".QuadPart");
        else
          spell(U, Start, End, P.Name, "(uint64_t)", ".QuadPart");
      }
      return true;
    case K::ObjectAttributes:
      return Direct && attribute(U, P, unsigned(Delta), Before, After);
    default:
      return false;
    }
  }

public:
  LifetimeLocals(const Lines &Code, const Scope &Body, const StackProof &Proof,
                 std::span<const Field> Fields, size_t Indent,
                 StackLayout Frame)
      : Code(Code), Body(Body), Proof(Proof), Fields(Fields), Indent(Indent),
        Frame(std::move(Frame)) {}

  std::optional<StackLayout> project(std::span<const RecordUse> Uses) {
    scalars();
    if (!declarations() || !calls())
      return std::nullopt;
    for (const auto &U : Uses)
      if (!use(U))
        return std::nullopt;
    if (Descriptor || !carriers())
      return std::nullopt;
    for (auto &[At, Insert] : Insertions) {
      // Anchor the insertion to a nonempty original range for Qt's mapper.
      Insert += Code.Source[At];
      Frame.Edits.push_back({At, At + 1, std::move(Insert)});
    }
    byteAddresses(Code, Body, Frame);
    return std::move(Frame);
  }
};
} // namespace

std::optional<StackLayout> lifetimeLocals(const Lines &Code, const Scope &Body,
                                          const StackProof &Proof,
                                          std::span<const Field> Fields,
                                          std::span<const RecordUse> Uses,
                                          size_t Indent, StackLayout Frame) {
  LifetimeLocals Locals(Code, Body, Proof, Fields, Indent, std::move(Frame));
  return Locals.project(Uses);
}

} // namespace neverd::reading::stack

//===- InteropNames.cpp - Names other tools write as text ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/debug/InteropNames.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Path.h"

#include <map>
#include <set>

namespace neverd::interop {

namespace {

llvm::Error failure(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), Why);
}

/// Hexadecimal digits, with or without 0x, as an address.
std::optional<uint64_t> hexAddress(llvm::StringRef Text) {
  Text = Text.trim();
  if (Text.starts_with_insensitive("0x"))
    Text = Text.drop_front(2);
  uint64_t Value = 0;
  if (Text.empty() || Text.size() > 16 ||
      !llvm::all_of(Text, llvm::isHexDigit) || Text.getAsInteger(16, Value))
    return std::nullopt;
  return Value;
}

class Budget {
public:
  explicit Budget(size_t Max) : Left(Max) {}
  llvm::Error take() {
    if (!Left)
      return failure("the file states more records than are read");
    --Left;
    return llvm::Error::success();
  }

private:
  size_t Left;
};

//===--------------------------------------------------------------------===//
// IDC
//===--------------------------------------------------------------------===//

/// An argument of an IDC call: a number, a string, or a call.
struct Arg {
  // Or: terms joined by '|', as flags are.
  enum Kind { Number, String, Call, Or, Other } K = Other;
  uint64_t Value = 0;
  std::string Text; // a string's bytes, or a call's name
  std::vector<Arg> Args;
};

class IDCReader {
public:
  explicit IDCReader(llvm::StringRef Text) : S(Text) {}

  /// Each call the script makes, with \p Visit, nested calls first.
  template <typename Fn> llvm::Error calls(Fn Visit) {
    while (true) {
      skipSpace();
      if (P >= S.size())
        return llvm::Error::success();
      if (isIdentStart(S[P])) {
        const llvm::StringRef Ident = identifier();
        skipSpace();
        if (P < S.size() && S[P] == '(') {
          ++P;
          Arg Call;
          Call.K = Arg::Call;
          Call.Text = Ident.str();
          if (llvm::Error Failure = arguments(Call.Args))
            return Failure;
          if (llvm::Error Failure = Visit(Call))
            return Failure;
        }
        continue;
      }
      if (S[P] == '"') {
        std::string Ignored;
        if (llvm::Error Failure = string(Ignored))
          return Failure;
        continue;
      }
      ++P;
    }
  }

private:
  static bool isIdentStart(char C) { return llvm::isAlpha(C) || C == '_'; }
  static bool isIdent(char C) { return llvm::isAlnum(C) || C == '_'; }

  void skipSpace() {
    while (P < S.size()) {
      if (llvm::isSpace(S[P])) {
        ++P;
      } else if (S.substr(P).starts_with("//") || S[P] == '#') {
        // A comment, or a preprocessor line.
        P = S.find('\n', P);
        if (P == llvm::StringRef::npos)
          P = S.size();
      } else if (S.substr(P).starts_with("/*")) {
        P = S.find("*/", P + 2);
        P = P == llvm::StringRef::npos ? S.size() : P + 2;
      } else {
        return;
      }
    }
  }

  llvm::StringRef identifier() {
    const size_t Start = P;
    while (P < S.size() && isIdent(S[P]))
      ++P;
    return S.slice(Start, P);
  }

  llvm::Error string(std::string &Out) {
    ++P; // the opening quote
    while (P < S.size() && S[P] != '"') {
      char C = S[P++];
      if (C != '\\') {
        Out.push_back(C);
        continue;
      }
      if (P >= S.size())
        break;
      C = S[P++];
      switch (C) {
      case 'n':
        Out.push_back('\n');
        break;
      case 'r':
        Out.push_back('\r');
        break;
      case 't':
        Out.push_back('\t');
        break;
      case 'x': {
        unsigned Value = 0, Digits = 0;
        while (P < S.size() && Digits < 2 && llvm::isHexDigit(S[P])) {
          Value = Value * 16 + llvm::hexDigitValue(S[P++]);
          ++Digits;
        }
        Out.push_back(char(Value));
        break;
      }
      default:
        if (C >= '0' && C <= '7') {
          unsigned Value = C - '0', Digits = 1;
          while (P < S.size() && Digits < 3 && S[P] >= '0' && S[P] <= '7') {
            Value = Value * 8 + (S[P++] - '0');
            ++Digits;
          }
          Out.push_back(char(Value));
        } else {
          Out.push_back(C);
        }
      }
    }
    if (P >= S.size())
      return failure("an IDC string has no end");
    ++P; // the closing quote
    return llvm::Error::success();
  }

  /// One term of an argument: a string, a number, a call, or a constant
  /// the reader knows; anything else leaves \p A of kind Other.
  llvm::Error primary(Arg &A) {
    if (P >= S.size())
      return llvm::Error::success();
    if (S[P] == '"') {
      A.K = Arg::String;
      if (llvm::Error Failure = string(A.Text))
        return Failure;
      // Adjacent literals join, as in C.
      for (skipSpace(); P < S.size() && S[P] == '"'; skipSpace())
        if (llvm::Error Failure = string(A.Text))
          return Failure;
    } else if (llvm::isDigit(S[P])) {
      const size_t Start = P;
      while (P < S.size() && (llvm::isAlnum(S[P])))
        ++P;
      llvm::StringRef Digits = S.slice(Start, P);
      A.K = Digits.getAsInteger(0, A.Value) ? Arg::Other : Arg::Number;
    } else if (isIdentStart(S[P])) {
      const llvm::StringRef Ident = identifier();
      skipSpace();
      if (P < S.size() && S[P] == '(') {
        ++P;
        A.K = Arg::Call;
        A.Text = Ident.str();
        if (llvm::Error Failure = arguments(A.Args))
          return Failure;
      } else if (Ident == "BADADDR") {
        A.K = Arg::Number;
        A.Value = ~uint64_t(0);
      } else if (Ident == "FUNC_NORET") {
        A.K = Arg::Number;
        A.Value = 1;
      }
    }
    return llvm::Error::success();
  }

  /// The arguments of a call, past its '(', to its ')'.
  llvm::Error arguments(std::vector<Arg> &Out) {
    unsigned Guard = 0;
    while (true) {
      if (++Guard > 64)
        return failure("an IDC call has too many arguments");
      skipSpace();
      if (P >= S.size())
        return failure("an IDC call has no end");
      if (S[P] == ')') {
        ++P;
        return llvm::Error::success();
      }
      Arg A;
      if (llvm::Error Failure = primary(A))
        return Failure;
      // Terms joined by '|', as `get_func_flags(ea) | FUNC_NORET`.
      skipSpace();
      if (A.K != Arg::Other && A.K != Arg::String && P + 1 < S.size() &&
          S[P] == '|' && S[P + 1] != '|') {
        Arg Joined;
        Joined.K = Arg::Or;
        Joined.Args.push_back(std::move(A));
        while (P + 1 < S.size() && S[P] == '|' && S[P + 1] != '|') {
          ++P;
          skipSpace();
          Arg Term;
          if (llvm::Error Failure = primary(Term))
            return Failure;
          if (Term.K == Arg::Other || Term.K == Arg::String) {
            Joined.K = Arg::Other;
            break;
          }
          Joined.Args.push_back(std::move(Term));
          skipSpace();
        }
        A = std::move(Joined);
      }
      // Anything else is no argument the reader takes: skip to the next
      // comma or the end of the call, nested parentheses and all.
      unsigned Depth = 0;
      while (P < S.size()) {
        skipSpace();
        if (P >= S.size())
          break;
        const char C = S[P];
        if (C == '"') {
          std::string Ignored;
          if (llvm::Error Failure = string(Ignored))
            return Failure;
          A.K = Arg::Other;
          continue;
        }
        if (Depth == 0 && (C == ',' || C == ')'))
          break;
        if (C == '(')
          ++Depth;
        else if (C == ')')
          --Depth;
        A.K = Arg::Other;
        ++P;
      }
      Out.push_back(std::move(A));
      if (P < S.size() && S[P] == ',')
        ++P;
    }
  }

  llvm::StringRef S;
  size_t P = 0;
};

/// A name IDA keeps: no name, or one IDA makes up, is none.
bool givenName(llvm::StringRef Name) { return !Name.empty(); }

llvm::Expected<Records> readIDC(llvm::StringRef Text, size_t MaxRecords) {
  Records Out;
  Budget Left(MaxRecords);
  std::map<uint64_t, size_t> FunctionAt;
  const auto FunctionStarting =
      [&](uint64_t Start) -> llvm::Expected<interop::Function *> {
    if (auto It = FunctionAt.find(Start); It != FunctionAt.end())
      return &Out.Functions[It->second];
    if (llvm::Error Failure = Left.take())
      return std::move(Failure);
    FunctionAt[Start] = Out.Functions.size();
    Out.Functions.push_back({Start, std::nullopt, {}, std::nullopt});
    return &Out.Functions.back();
  };
  const auto IsNumber = [](const std::vector<Arg> &A, size_t I) {
    return I < A.size() && A[I].K == Arg::Number;
  };
  const auto IsString = [](const std::vector<Arg> &A, size_t I) {
    return I < A.size() && A[I].K == Arg::String;
  };
  IDCReader Reader(Text);
  bool SawCall = false;
  llvm::Error Failure = Reader.calls([&](const Arg &Call) -> llvm::Error {
    const llvm::StringRef Name = Call.Text;
    const auto &A = Call.Args;
    SawCall = true;
    if ((Name == "set_name" || Name == "MakeName" || Name == "MakeNameEx") &&
        IsNumber(A, 0) && IsString(A, 1)) {
      if (!givenName(A[1].Text))
        return llvm::Error::success();
      if (llvm::Error E = Left.take())
        return E;
      Out.Names.push_back({A[0].Value, A[1].Text});
    } else if ((Name == "set_cmt" || Name == "MakeComm" ||
                Name == "MakeRptCmt") &&
               IsNumber(A, 0) && IsString(A, 1)) {
      if (A[1].Text.empty())
        return llvm::Error::success();
      if (llvm::Error E = Left.take())
        return E;
      const bool Repeatable =
          Name == "MakeRptCmt" ||
          (Name == "set_cmt" && IsNumber(A, 2) && A[2].Value);
      Out.Comments.push_back({A[0].Value, A[1].Text, Repeatable});
    } else if ((Name == "add_func" || Name == "MakeFunction") &&
               IsNumber(A, 0)) {
      auto F = FunctionStarting(A[0].Value);
      if (!F)
        return F.takeError();
      if (IsNumber(A, 1) && A[1].Value != ~uint64_t(0) &&
          A[1].Value != 0xFFFFFFFFu && A[1].Value > A[0].Value)
        (*F)->End = A[1].Value;
    } else if ((Name == "set_func_flags" || Name == "SetFunctionFlags") &&
               IsNumber(A, 0) && A.size() > 1) {
      // FUNC_NORET: the function does not return. Flags joined to the
      // function's own (get_func_flags(ea) | FUNC_NORET) only add theirs.
      std::optional<bool> NoReturn;
      if (A[1].K == Arg::Number) {
        NoReturn = (A[1].Value & 1) != 0;
      } else if (A[1].K == Arg::Or) {
        bool Known = true, Adds = false;
        for (const Arg &Term : A[1].Args) {
          if (Term.K == Arg::Number)
            Adds |= Term.Value & 1;
          else if (!(Term.K == Arg::Call &&
                     (Term.Text == "get_func_flags" ||
                      Term.Text == "GetFunctionFlags") &&
                     IsNumber(Term.Args, 0) &&
                     Term.Args[0].Value == A[0].Value))
            Known = false;
        }
        if (Known && Adds)
          NoReturn = true;
      }
      if (auto It = FunctionAt.find(A[0].Value);
          It != FunctionAt.end() && NoReturn)
        Out.Functions[It->second].NoReturn = *NoReturn;
    } else if ((Name == "apply_type" || Name == "SetType") && IsNumber(A, 0)) {
      // A type IDC applies to a function it made: its declaration, as a
      // string or through parse_decl.
      std::string Declaration;
      if (IsString(A, 1))
        Declaration = A[1].Text;
      else if (A.size() > 1 && A[1].K == Arg::Call &&
               (A[1].Text == "parse_decl" || A[1].Text == "ParseType") &&
               IsString(A[1].Args, 0))
        Declaration = A[1].Args[0].Text;
      if (auto It = FunctionAt.find(A[0].Value);
          It != FunctionAt.end() && !Declaration.empty())
        Out.Functions[It->second].Declaration =
            llvm::StringRef(Declaration).trim().rtrim(';').str();
    }
    return llvm::Error::success();
  });
  if (Failure)
    return std::move(Failure);
  if (!SawCall)
    return failure("the IDC script makes no call");
  return Out;
}

//===--------------------------------------------------------------------===//
// nm
//===--------------------------------------------------------------------===//

/// One line of an nm symbol list: its address, kind and name, where it
/// gives an address.
struct NmLine {
  uint64_t Address = 0;
  char Kind = 0;
  llvm::StringRef Name;
};

/// The line as nm writes it: `ADDRESS KIND NAME`, or `ADDRESS SIZE KIND
/// NAME` (-S); an undefined symbol's line, `KIND NAME`, has no address.
std::optional<std::optional<NmLine>> nmLine(llvm::StringRef Line) {
  llvm::SmallVector<llvm::StringRef, 6> Words;
  Line.trim().split(Words, ' ', -1, /*KeepEmpty=*/false);
  static constexpr llvm::StringLiteral Kinds = "AaBbCcDdGgIiNnPpRrSsTtUuVvWw-?";
  const auto IsKind = [&](llvm::StringRef W) {
    return W.size() == 1 && Kinds.contains(W[0]);
  };
  if (Words.size() >= 2 && IsKind(Words[0]))
    return std::optional<NmLine>();
  size_t K = 1;
  if (Words.size() >= 4 && hexAddress(Words[1]) && IsKind(Words[2]))
    K = 2;
  if (Words.size() < K + 2 || !IsKind(Words[K]))
    return std::nullopt;
  const auto Address = hexAddress(Words[0]);
  if (!Address || Words[0].size() < 4)
    return std::nullopt;
  const size_t NameAt = Words[K + 1].data() - Line.data();
  return std::optional<NmLine>(
      NmLine{*Address, Words[K][0], Line.substr(NameAt).trim()});
}

llvm::Expected<Records> readNm(llvm::StringRef Text, size_t MaxRecords) {
  Records Out;
  Budget Left(MaxRecords);
  llvm::SmallVector<llvm::StringRef, 0> Lines;
  Text.split(Lines, '\n');
  size_t Read = 0;
  for (llvm::StringRef Line : Lines) {
    Line = Line.rtrim("\r");
    if (Line.trim().empty() || Line.ends_with(":"))
      continue; // a blank line, or the name of a member nm lists
    const auto Parsed = nmLine(Line);
    if (!Parsed)
      return failure("a line of the symbol list is none nm writes: " +
                     Line.take_front(80));
    ++Read;
    if (!*Parsed)
      continue;
    const NmLine &L = **Parsed;
    // Undefined, debugging and absolute symbols name no address of the
    // program's.
    if (llvm::StringRef("UuNn-?aA").contains(L.Kind))
      continue;
    if (llvm::Error Failure = Left.take())
      return std::move(Failure);
    Out.Names.push_back({L.Address, L.Name.str()});
    if (L.Kind == 'T' || L.Kind == 't' || L.Kind == 'W' || L.Kind == 'w') {
      if (llvm::Error Failure = Left.take())
        return std::move(Failure);
      Out.Functions.push_back({L.Address, std::nullopt, {}, std::nullopt});
    }
  }
  if (!Read)
    return failure("the symbol list names no symbol");
  return Out;
}

//===--------------------------------------------------------------------===//
// CSV
//===--------------------------------------------------------------------===//

/// The fields of a CSV row as RFC 4180 quotes them; \p At moves past it.
llvm::Expected<std::vector<std::string>> csvRow(llvm::StringRef Text,
                                                size_t &At) {
  std::vector<std::string> Fields(1);
  bool Quoted = false;
  while (At < Text.size()) {
    const char C = Text[At++];
    if (Quoted) {
      if (C != '"') {
        Fields.back().push_back(C);
      } else if (At < Text.size() && Text[At] == '"') {
        Fields.back().push_back('"');
        ++At;
      } else {
        Quoted = false;
      }
      continue;
    }
    if (C == '"' && Fields.back().empty())
      Quoted = true;
    else if (C == ',')
      Fields.emplace_back();
    else if (C == '\n')
      break;
    else if (C != '\r')
      Fields.back().push_back(C);
  }
  if (Quoted)
    return failure("a quoted CSV field has no end");
  return Fields;
}

llvm::Expected<Records> readCSV(llvm::StringRef Text, size_t MaxRecords) {
  Records Out;
  Budget Left(MaxRecords);
  size_t At = 0;
  // Columns by a header's names, else address, name and comment.
  size_t AddressAt = 0, NameAt = 1, CommentAt = 2;
  bool First = true;
  size_t Rows = 0;
  while (At < Text.size()) {
    auto Row = csvRow(Text, At);
    if (!Row)
      return Row.takeError();
    if (Row->size() == 1 && llvm::StringRef((*Row)[0]).trim().empty())
      continue;
    if (First) {
      First = false;
      std::optional<size_t> A, N, C;
      for (size_t K = 0; K < Row->size(); ++K) {
        const std::string Header = llvm::StringRef((*Row)[K]).trim().lower();
        if (Header == "address" || Header == "addr" || Header == "ea" ||
            Header == "location" || Header == "start")
          A = K;
        else if (Header == "name" || Header == "symbol" || Header == "label")
          N = K;
        else if (Header == "comment" || Header == "cmt")
          C = K;
      }
      if (A && N) {
        AddressAt = *A;
        NameAt = *N;
        CommentAt = C ? *C : ~size_t(0);
        continue;
      }
    }
    if (Row->size() <= std::max(AddressAt, NameAt))
      return failure("a CSV row has no address and name: " +
                     llvm::StringRef((*Row)[0]).take_front(80));
    const auto Address = hexAddress((*Row)[AddressAt]);
    if (!Address)
      return failure("a CSV row's address is no hexadecimal number: " +
                     llvm::StringRef((*Row)[AddressAt]).take_front(80));
    ++Rows;
    const std::string Name = llvm::StringRef((*Row)[NameAt]).trim().str();
    if (!Name.empty()) {
      if (llvm::Error Failure = Left.take())
        return std::move(Failure);
      Out.Names.push_back({*Address, Name});
    }
    if (CommentAt < Row->size() && !(*Row)[CommentAt].empty()) {
      if (llvm::Error Failure = Left.take())
        return std::move(Failure);
      Out.Comments.push_back({*Address, (*Row)[CommentAt], false});
    }
  }
  if (!Rows)
    return failure("the CSV table has no row");
  return Out;
}

//===--------------------------------------------------------------------===//
// Ghidra XML
//===--------------------------------------------------------------------===//

/// Text with XML's character and entity references read back.
std::string unescapeXML(llvm::StringRef Text) {
  std::string Out;
  for (size_t I = 0; I < Text.size();) {
    if (Text[I] != '&') {
      Out.push_back(Text[I++]);
      continue;
    }
    const size_t End = Text.find(';', I);
    if (End == llvm::StringRef::npos || End - I > 10) {
      Out.push_back(Text[I++]);
      continue;
    }
    const llvm::StringRef Entity = Text.slice(I + 1, End);
    uint32_t Code = 0;
    bool Known = true;
    if (Entity == "lt")
      Code = '<';
    else if (Entity == "gt")
      Code = '>';
    else if (Entity == "amp")
      Code = '&';
    else if (Entity == "quot")
      Code = '"';
    else if (Entity == "apos")
      Code = '\'';
    else if (Entity.starts_with("#x"))
      Known = !Entity.drop_front(2).getAsInteger(16, Code);
    else if (Entity.starts_with("#"))
      Known = !Entity.drop_front(1).getAsInteger(10, Code);
    else
      Known = false;
    if (!Known || Code > 0x10FFFF) {
      Out.push_back(Text[I++]);
      continue;
    }
    char Buffer[4];
    char *Next = Buffer;
    llvm::ConvertCodePointToUTF8(Code, Next);
    Out.append(Buffer, Next);
    I = End + 1;
  }
  return Out;
}

struct XMLTag {
  llvm::StringRef Name;
  std::map<std::string, std::string> Attributes;
  bool Closing = false, Empty = false;
};

/// A Ghidra address: hexadecimal, after its address space's name.
std::optional<uint64_t> ghidraAddress(llvm::StringRef Text) {
  if (const size_t Colon = Text.rfind(':'); Colon != llvm::StringRef::npos)
    Text = Text.drop_front(Colon + 1);
  return hexAddress(Text);
}

/// A name Ghidra makes up from an address, as FUN_00401000 is.
bool ghidraDefaultName(llvm::StringRef Name) {
  for (llvm::StringRef Prefix :
       {"FUN_", "LAB_", "DAT_", "PTR_", "SUB_", "thunk_FUN_", "switchD_",
        "caseD_", "EXT_FUN_"})
    if (Name.consume_front(Prefix))
      return !Name.empty() && llvm::all_of(Name, llvm::isHexDigit);
  return false;
}

llvm::Expected<Records> readGhidraXML(llvm::StringRef Text, size_t MaxRecords) {
  Records Out;
  Budget Left(MaxRecords);
  if (!Text.contains("<PROGRAM"))
    return failure("the XML file is no program Ghidra exported");
  // Within a FUNCTION element: the function it states.
  std::optional<Function> Open;
  std::string OpenName;
  for (size_t P = Text.find('<'); P != llvm::StringRef::npos;
       P = Text.find('<', P)) {
    const llvm::StringRef Rest = Text.substr(P);
    if (Rest.starts_with("<?") || Rest.starts_with("<!--") ||
        Rest.starts_with("<!")) {
      const llvm::StringRef End = Rest.starts_with("<?")     ? "?>"
                                  : Rest.starts_with("<!--") ? "-->"
                                                             : ">";
      const size_t Stop = Text.find(End, P);
      if (Stop == llvm::StringRef::npos)
        return failure("an XML declaration or comment has no end");
      P = Stop + End.size();
      continue;
    }
    // The tag: its name and attributes.
    XMLTag Tag;
    size_t Q = P + 1;
    if (Q < Text.size() && Text[Q] == '/') {
      Tag.Closing = true;
      ++Q;
    }
    const size_t NameStart = Q;
    while (Q < Text.size() && !llvm::isSpace(Text[Q]) && Text[Q] != '>' &&
           Text[Q] != '/')
      ++Q;
    Tag.Name = Text.slice(NameStart, Q);
    while (Q < Text.size() && Text[Q] != '>') {
      if (llvm::isSpace(Text[Q])) {
        ++Q;
        continue;
      }
      if (Text[Q] == '/') {
        Tag.Empty = true;
        ++Q;
        continue;
      }
      const size_t KeyStart = Q;
      while (Q < Text.size() && Text[Q] != '=' && !llvm::isSpace(Text[Q]) &&
             Text[Q] != '>')
        ++Q;
      const llvm::StringRef Key = Text.slice(KeyStart, Q);
      while (Q < Text.size() && llvm::isSpace(Text[Q]))
        ++Q;
      if (Q >= Text.size() || Text[Q] != '=')
        continue;
      ++Q;
      while (Q < Text.size() && llvm::isSpace(Text[Q]))
        ++Q;
      if (Q >= Text.size() || (Text[Q] != '"' && Text[Q] != '\''))
        return failure("an XML attribute has no quoted value");
      const char Quote = Text[Q++];
      const size_t ValueEnd = Text.find(Quote, Q);
      if (ValueEnd == llvm::StringRef::npos)
        return failure("an XML attribute's value has no end");
      Tag.Attributes[Key.str()] = unescapeXML(Text.slice(Q, ValueEnd));
      Q = ValueEnd + 1;
    }
    if (Q >= Text.size())
      return failure("an XML tag has no end");
    P = Q + 1;
    // The text up to the next tag, for elements whose content is text.
    const auto Content = [&]() {
      const size_t Stop = Text.find('<', P);
      return unescapeXML(
          Text.slice(P, Stop == llvm::StringRef::npos ? Text.size() : Stop));
    };
    const auto Attribute = [&](llvm::StringRef Key) -> llvm::StringRef {
      const auto It = Tag.Attributes.find(Key.str());
      return It == Tag.Attributes.end() ? llvm::StringRef() : It->second;
    };
    if (Tag.Closing) {
      if (Tag.Name == "FUNCTION" && Open) {
        if (llvm::Error Failure = Left.take())
          return std::move(Failure);
        Out.Functions.push_back(std::move(*Open));
        if (!OpenName.empty() && !ghidraDefaultName(OpenName)) {
          if (llvm::Error Failure = Left.take())
            return std::move(Failure);
          Out.Names.push_back({Out.Functions.back().Start, OpenName});
        }
        Open.reset();
      }
      continue;
    }
    if (Tag.Name == "SYMBOL") {
      const auto Address = ghidraAddress(Attribute("ADDRESS"));
      const llvm::StringRef Name = Attribute("NAME");
      // A name Ghidra made up, and a label beside an address's primary
      // name, are none to give it.
      if (!Address || Name.empty() || Attribute("SOURCE_TYPE") == "DEFAULT" ||
          Attribute("PRIMARY") == "n" || ghidraDefaultName(Name))
        continue;
      const llvm::StringRef Space = Attribute("NAMESPACE");
      if (llvm::Error Failure = Left.take())
        return std::move(Failure);
      Out.Names.push_back({*Address, Space.empty() || Space == "Global"
                                         ? Name.str()
                                         : (Space + "::" + Name).str()});
    } else if (Tag.Name == "FUNCTION") {
      const auto Start = ghidraAddress(Attribute("ENTRY_POINT"));
      if (!Start)
        return failure("a Ghidra function has no entry point");
      Open = Function{*Start, std::nullopt, {}, std::nullopt};
      OpenName = Attribute("NAME").str();
      if (Tag.Empty) {
        if (llvm::Error Failure = Left.take())
          return std::move(Failure);
        Out.Functions.push_back(std::move(*Open));
        Open.reset();
      }
    } else if (Tag.Name == "ADDRESS_RANGE" && Open && !Open->End) {
      if (const auto End = ghidraAddress(Attribute("END"));
          End && *End >= Open->Start)
        Open->End = *End + 1; // Ghidra's end is the range's last byte
    } else if (Tag.Name == "TYPEINFO_CMT" && Open && !Tag.Empty) {
      Open->Declaration = llvm::StringRef(Content()).trim().str();
    } else if (Tag.Name == "COMMENT" && !Tag.Empty) {
      const auto Address = ghidraAddress(Attribute("ADDRESS"));
      const std::string Text = Content();
      if (!Address || llvm::StringRef(Text).trim().empty())
        continue;
      if (llvm::Error Failure = Left.take())
        return std::move(Failure);
      Out.Comments.push_back(
          {*Address, Text, Attribute("TYPE") == "repeatable"});
    }
  }
  return Out;
}

} // namespace

llvm::StringRef formatName(Format F) {
  switch (F) {
  case Format::IDC:
    return "idc";
  case Format::Nm:
    return "nm";
  case Format::CSV:
    return "csv";
  case Format::GhidraXML:
    return "ghidra-xml";
  }
  return "";
}

std::optional<Format> formatNamed(llvm::StringRef Name) {
  for (Format F : {Format::IDC, Format::Nm, Format::CSV, Format::GhidraXML})
    if (formatName(F) == Name)
      return F;
  return std::nullopt;
}

llvm::Expected<Format> detectFormat(llvm::StringRef FileName,
                                    llvm::StringRef Text) {
  const llvm::StringRef Head = Text.take_front(4096);
  if (Head.ltrim().starts_with("<") && Head.contains("<PROGRAM"))
    return Format::GhidraXML;
  if (Head.contains("#include <idc.idc>") ||
      Head.contains("#include \"idc.idc\""))
    return Format::IDC;
  const std::string Extension = llvm::sys::path::extension(FileName).lower();
  if (Extension == ".idc")
    return Format::IDC;
  if (Extension == ".xml")
    return Format::GhidraXML;
  if (Extension == ".csv")
    return Format::CSV;
  // A symbol list: most of its first lines are as nm writes them.
  llvm::SmallVector<llvm::StringRef, 32> Lines;
  Head.split(Lines, '\n', 32);
  // The last line may be cut where the head ends.
  const size_t Whole = Lines.size() > 1 && Head.size() < Text.size()
                           ? Lines.size() - 1
                           : Lines.size();
  size_t Matched = 0, Considered = 0;
  for (size_t K = 0; K < Whole; ++K) {
    const llvm::StringRef Line = Lines[K].rtrim("\r");
    if (Line.trim().empty() || Line.ends_with(":"))
      continue;
    ++Considered;
    Matched += nmLine(Line).has_value();
  }
  if (Considered && Matched == Considered)
    return Format::Nm;
  return failure("the format of " + llvm::sys::path::filename(FileName) +
                 " is none of idc, nm, csv or ghidra-xml; name one");
}

llvm::Expected<Records> read(Format F, llvm::StringRef Text,
                             size_t MaxRecords) {
  switch (F) {
  case Format::IDC:
    return readIDC(Text, MaxRecords);
  case Format::Nm:
    return readNm(Text, MaxRecords);
  case Format::CSV:
    return readCSV(Text, MaxRecords);
  case Format::GhidraXML:
    return readGhidraXML(Text, MaxRecords);
  }
  return failure("no such format");
}

//===--------------------------------------------------------------------===//
// Writers
//===--------------------------------------------------------------------===//

namespace {

std::string hexDigits(uint64_t Value, unsigned Width) {
  std::string Digits = llvm::utohexstr(Value, /*LowerCase=*/false);
  if (Digits.size() < Width)
    Digits.insert(0, Width - Digits.size(), '0');
  return Digits;
}

std::string cHex(uint64_t Value) { return "0x" + hexDigits(Value, 1); }

/// A string literal of IDC or C: control bytes as three octal digits, which
/// no following digit extends.
std::string idcString(llvm::StringRef Text) {
  std::string Out = "\"";
  for (unsigned char C : Text) {
    if (C == '\\' || C == '"') {
      Out += '\\';
      Out += char(C);
    } else if (C == '\n') {
      Out += "\\n";
    } else if (C < 0x20 || C == 0x7F) {
      Out += '\\';
      Out += char('0' + (C >> 6));
      Out += char('0' + ((C >> 3) & 7));
      Out += char('0' + (C & 7));
    } else {
      Out += char(C);
    }
  }
  return Out + "\"";
}

/// A string literal of Python 3, whose source is UTF-8.
std::string pythonString(llvm::StringRef Text) {
  std::string Out = "\"";
  for (unsigned char C : Text) {
    if (C == '\\' || C == '"') {
      Out += '\\';
      Out += char(C);
    } else if (C == '\n') {
      Out += "\\n";
    } else if (C < 0x20 || C == 0x7F) {
      Out += "\\x" + hexDigits(C, 2);
    } else {
      Out += char(C);
    }
  }
  return Out + "\"";
}

/// A string literal of Java in ASCII: a control character by its escape or
/// in octal, since Java reads \uXXXX before it reads the literal and a
/// line break so spelled ends it; every character past ASCII as the UTF-16
/// units \uXXXX spells, so that the script compiles in any encoding.
std::string javaString(llvm::StringRef Text) {
  std::string Out = "\"";
  const auto Unit = [&](uint32_t U) {
    Out += "\\u" + llvm::utohexstr(U, /*LowerCase=*/true, 4);
  };
  for (size_t I = 0; I < Text.size();) {
    const unsigned char C = Text[I];
    if (C < 0x80) {
      if (C == '\\' || C == '"') {
        Out += '\\';
        Out += char(C);
      } else if (C == '\n') {
        Out += "\\n";
      } else if (C == '\r') {
        Out += "\\r";
      } else if (C == '\t') {
        Out += "\\t";
      } else if (C < 0x20 || C == 0x7F) {
        Out += '\\';
        Out += char('0' + (C >> 6));
        Out += char('0' + ((C >> 3) & 7));
        Out += char('0' + (C & 7));
      } else {
        Out += char(C);
      }
      ++I;
      continue;
    }
    llvm::UTF32 Code = 0;
    const auto *Start = reinterpret_cast<const llvm::UTF8 *>(Text.data() + I);
    const llvm::UTF8 *Next = Start;
    llvm::UTF32 *Target = &Code;
    if (llvm::ConvertUTF8toUTF32(
            &Next, reinterpret_cast<const llvm::UTF8 *>(Text.end()), &Target,
            Target + 1, llvm::strictConversion) != llvm::conversionOK &&
        Target == &Code) {
      Unit(0xFFFD);
      ++I;
      continue;
    }
    I += Next - Start;
    if (Code >= 0x10000) {
      Code -= 0x10000;
      Unit(0xD800 + (Code >> 10));
      Unit(0xDC00 + (Code & 0x3FF));
    } else {
      Unit(Code);
    }
  }
  return Out + "\"";
}

/// Text in XML, or none where it holds a character XML 1.0 has no place
/// for.
std::optional<std::string> xmlText(llvm::StringRef Text) {
  std::string Out;
  for (unsigned char C : Text) {
    switch (C) {
    case '&':
      Out += "&amp;";
      break;
    case '<':
      Out += "&lt;";
      break;
    case '>':
      Out += "&gt;";
      break;
    case '"':
      Out += "&quot;";
      break;
    case '\'':
      Out += "&apos;";
      break;
    default:
      if (C < 0x20 && C != '\t' && C != '\n' && C != '\r')
        return std::nullopt;
      Out += char(C);
    }
  }
  return Out;
}

/// A field of CSV, quoted where it holds a comma, a quote or a line break.
std::string csvField(llvm::StringRef Text) {
  if (Text.find_first_of(",\"\r\n") == llvm::StringRef::npos)
    return Text.str();
  std::string Out = "\"";
  for (char C : Text) {
    if (C == '"')
      Out += '"';
    Out += C;
  }
  return Out + "\"";
}

/// The records by address: functions, names and comments.
struct Sorted {
  std::vector<const Function *> Functions;
  std::vector<const Name *> Names;
  std::vector<const Comment *> Comments;
  explicit Sorted(const Records &R) {
    for (const Function &F : R.Functions)
      Functions.push_back(&F);
    for (const Name &N : R.Names)
      Names.push_back(&N);
    for (const Comment &C : R.Comments)
      Comments.push_back(&C);
    llvm::stable_sort(Functions, [](const Function *A, const Function *B) {
      return A->Start < B->Start;
    });
    llvm::stable_sort(Names, [](const Name *A, const Name *B) {
      return A->Address < B->Address;
    });
    llvm::stable_sort(Comments, [](const Comment *A, const Comment *B) {
      return A->Address < B->Address;
    });
  }
};

const Program::Section *sectionOf(const Program &P, uint64_t Address) {
  for (const Program::Section &S : P.Sections)
    if (Address >= S.Start && Address - S.Start < S.Size)
      return &S;
  return nullptr;
}

/// An IDC script: each call in a part of at most this many, as IDA's own
/// dumps keep their functions short.
constexpr size_t kIDCPartCalls = 2048;

Written writeIDC(const Records &R, const Program &P) {
  const Sorted By(R);
  std::vector<std::string> Calls;
  for (const Function *F : By.Functions) {
    Calls.push_back("add_func(" + cHex(F->Start) + ", " +
                    (F->End ? cHex(*F->End) : std::string("BADADDR")) + ");");
    if (F->NoReturn && *F->NoReturn)
      Calls.push_back("set_func_flags(" + cHex(F->Start) + ", get_func_flags(" +
                      cHex(F->Start) + ") | FUNC_NORET);");
    if (!F->Declaration.empty())
      Calls.push_back("apply_type(" + cHex(F->Start) + ", parse_decl(" +
                      idcString(F->Declaration + ";") +
                      ", PT_SILENT), TINFO_DEFINITE);");
  }
  for (const Name *N : By.Names)
    Calls.push_back("set_name(" + cHex(N->Address) + ", " + idcString(N->Text) +
                    ", SN_NOWARN | SN_NOCHECK);");
  for (const Comment *C : By.Comments)
    Calls.push_back("set_cmt(" + cHex(C->Address) + ", " + idcString(C->Text) +
                    ", " + (C->Repeatable ? "1" : "0") + ");");
  std::string Out = "// The names, comments and functions NeverD gives " +
                    P.Name +
                    ".\n// Run it in IDA with File > Script file.\n\n"
                    "#include <idc.idc>\n";
  const size_t Parts = (Calls.size() + kIDCPartCalls - 1) / kIDCPartCalls;
  for (size_t Part = 0; Part < Parts; ++Part) {
    Out += "\nstatic Part" + std::to_string(Part) + "(void)\n{\n";
    for (size_t K = Part * kIDCPartCalls;
         K < Calls.size() && K < (Part + 1) * kIDCPartCalls; ++K)
      Out += "  " + Calls[K] + "\n";
    Out += "}\n";
  }
  Out += "\nstatic main(void)\n{\n";
  for (size_t Part = 0; Part < Parts; ++Part)
    Out += "  Part" + std::to_string(Part) + "();\n";
  Out += "}\n";
  return {std::move(Out), 0};
}

Written writeIDAPython(const Records &R, const Program &P) {
  const Sorted By(R);
  std::string Out = "# The names, comments and functions NeverD gives " +
                    P.Name +
                    ".\n# Run it in IDA 7.4 or later with File > Script "
                    "file.\nimport ida_nalt\nimport idc\n\n"
                    "# Where NeverD read the image: each address lies as far "
                    "from where IDA\n# loaded it.\nBASE = " +
                    cHex(P.ImageBase) +
                    "\nDELTA = ida_nalt.get_imagebase() - BASE\n\n"
                    "FUNCTIONS = [\n";
  for (const Function *F : By.Functions)
    Out += "    (" + cHex(F->Start) + ", " +
           (F->End ? cHex(*F->End) : std::string("idc.BADADDR")) + ", " +
           (F->Declaration.empty() ? std::string("None")
                                   : pythonString(F->Declaration + ";")) +
           ", " + (F->NoReturn && *F->NoReturn ? "True" : "False") + "),\n";
  Out += "]\n\nNAMES = [\n";
  for (const Name *N : By.Names)
    Out += "    (" + cHex(N->Address) + ", " + pythonString(N->Text) + "),\n";
  Out += "]\n\nCOMMENTS = [\n";
  for (const Comment *C : By.Comments)
    Out += "    (" + cHex(C->Address) + ", " + pythonString(C->Text) + ", " +
           (C->Repeatable ? "1" : "0") + "),\n";
  Out += "]\n\n"
         "for ea, end, decl, noreturn in FUNCTIONS:\n"
         "    ea += DELTA\n"
         "    if end != idc.BADADDR:\n"
         "        end += DELTA\n"
         "    idc.add_func(ea, end)\n"
         "    if noreturn:\n"
         "        idc.set_func_flags(ea, idc.get_func_flags(ea) | "
         "idc.FUNC_NORET)\n"
         "    if decl:\n"
         "        tinfo = idc.parse_decl(decl, idc.PT_SILENT)\n"
         "        if tinfo:\n"
         "            idc.apply_type(ea, tinfo, idc.TINFO_DEFINITE)\n"
         "for ea, name in NAMES:\n"
         "    idc.set_name(ea + DELTA, name, idc.SN_NOWARN | idc.SN_NOCHECK)\n"
         "for ea, text, repeatable in COMMENTS:\n"
         "    idc.set_cmt(ea + DELTA, text, repeatable)\n";
  return {std::move(Out), 0};
}

Written writeGhidraXML(const Records &R, const Program &P) {
  const Sorted By(R);
  const unsigned Width = P.AddressBytes * 2;
  Written W;
  std::string &Out = W.Text;
  const std::string ProgramName = xmlText(P.Name).value_or("program");
  Out = "<?xml version=\"1.0\" standalone=\"yes\"?>\n"
        "<?program_dtd version=\"1\"?>\n<PROGRAM NAME=\"" +
        ProgramName + "\">\n";
  // The name each function start has, for its FUNCTION element.
  std::map<uint64_t, std::string> Named;
  for (const Name *N : By.Names)
    Named[N->Address] = N->Text;
  Out += "  <SYMBOL_TABLE>\n";
  for (const Name *N : By.Names) {
    const auto Text = xmlText(N->Text);
    if (!Text) {
      ++W.Dropped;
      continue;
    }
    Out += "    <SYMBOL ADDRESS=\"" + hexDigits(N->Address, Width) +
           "\" NAME=\"" + *Text +
           "\" NAMESPACE=\"\" TYPE=\"global\" SOURCE_TYPE=\"USER_DEFINED\" "
           "PRIMARY=\"y\" />\n";
  }
  Out += "  </SYMBOL_TABLE>\n  <FUNCTIONS>\n";
  for (const Function *F : By.Functions) {
    const auto It = Named.find(F->Start);
    const auto Text = xmlText(It == Named.end() ? std::string() : It->second);
    Out += "    <FUNCTION ENTRY_POINT=\"" + hexDigits(F->Start, Width) + "\"";
    if (Text && !Text->empty())
      Out += " NAME=\"" + *Text + "\"";
    Out += " LIBRARY_FUNCTION=\"n\">\n";
    if (F->End && *F->End > F->Start)
      Out += "      <ADDRESS_RANGE START=\"" + hexDigits(F->Start, Width) +
             "\" END=\"" + hexDigits(*F->End - 1, Width) + "\" />\n";
    if (const auto Declaration = xmlText(F->Declaration);
        Declaration && !Declaration->empty())
      Out += "      <TYPEINFO_CMT>" + *Declaration + "</TYPEINFO_CMT>\n";
    Out += "    </FUNCTION>\n";
  }
  Out += "  </FUNCTIONS>\n  <COMMENTS>\n";
  for (const Comment *C : By.Comments) {
    const auto Text = xmlText(C->Text);
    if (!Text) {
      ++W.Dropped;
      continue;
    }
    Out += "    <COMMENT ADDRESS=\"" + hexDigits(C->Address, Width) +
           "\" TYPE=\"" + (C->Repeatable ? "repeatable" : "end-of-line") +
           "\">" + *Text + "</COMMENT>\n";
  }
  Out += "  </COMMENTS>\n</PROGRAM>\n";
  return W;
}

/// A Ghidra script in Java: its statements in methods of at most this many,
/// as a method's code may not exceed 64 KiB.
constexpr size_t kJavaPartStatements = 1024;

Written writeGhidraJava(const Records &R, const Program &P) {
  const Sorted By(R);
  std::vector<std::string> Statements;
  const auto Address = [](uint64_t A) { return "0x" + hexDigits(A, 1) + "L"; };
  for (const Function *F : By.Functions)
    Statements.push_back("function(" + Address(F->Start) + ");");
  for (const Name *N : By.Names)
    Statements.push_back("name(" + Address(N->Address) + ", " +
                         javaString(N->Text) + ");");
  for (const Comment *C : By.Comments)
    Statements.push_back(
        std::string(C->Repeatable ? "repeatable(" : "comment(") +
        Address(C->Address) + ", " + javaString(C->Text) + ");");
  std::string Out =
      "// The names, comments and functions NeverD gives " + P.Name +
      ".\n// Save it as NeverDNames.java in a script directory and run it "
      "from the Script Manager.\n//@category NeverD\n\n"
      "import ghidra.app.script.GhidraScript;\n"
      "import ghidra.program.model.address.Address;\n"
      "import ghidra.program.model.listing.CodeUnit;\n"
      "import ghidra.program.model.symbol.SourceType;\n\n"
      "public class NeverDNames extends GhidraScript {\n"
      "  // Where NeverD read the image: each address lies as far from where\n"
      "  // Ghidra loaded it.\n"
      "  private static final long BASE = " +
      Address(P.ImageBase) +
      ";\n  private long delta;\n  private int refused;\n\n"
      "  @Override\n  public void run() throws Exception {\n"
      "    delta = currentProgram.getImageBase().getOffset() - BASE;\n";
  const size_t Parts =
      (Statements.size() + kJavaPartStatements - 1) / kJavaPartStatements;
  for (size_t Part = 0; Part < Parts; ++Part)
    Out += "    part" + std::to_string(Part) + "();\n";
  // A statement Ghidra refuses, as a name it does not take, is reported and
  // the rest still run.
  Out +=
      "    if (refused > 0)\n"
      "      printerr(refused + \" statements were refused\");\n"
      "  }\n\n"
      "  private Address at(long a) {\n"
      "    return toAddr(a + delta);\n"
      "  }\n\n"
      "  private void refuse(long a, Exception e) {\n"
      "    ++refused;\n"
      "    printerr(\"at \" + at(a) + \": \" + e.getMessage());\n"
      "  }\n\n"
      "  private void function(long a) {\n"
      "    try {\n"
      "      if (getFunctionAt(at(a)) == null) createFunction(at(a), null);\n"
      "    } catch (Exception e) {\n"
      "      refuse(a, e);\n"
      "    }\n"
      "  }\n\n"
      "  private void name(long a, String n) {\n"
      "    try {\n"
      "      createLabel(at(a), n, true, SourceType.USER_DEFINED);\n"
      "    } catch (Exception e) {\n"
      "      refuse(a, e);\n"
      "    }\n"
      "  }\n\n"
      "  private void comment(long a, String t) {\n"
      "    try {\n"
      "      setEOLComment(at(a), t);\n"
      "    } catch (Exception e) {\n"
      "      refuse(a, e);\n"
      "    }\n"
      "  }\n\n"
      "  private void repeatable(long a, String t) {\n"
      "    try {\n"
      "      currentProgram.getListing().setComment(at(a),\n"
      "          CodeUnit.REPEATABLE_COMMENT, t);\n"
      "    } catch (Exception e) {\n"
      "      refuse(a, e);\n"
      "    }\n"
      "  }\n";
  for (size_t Part = 0; Part < Parts; ++Part) {
    Out += "\n  private void part" + std::to_string(Part) + "() {\n";
    for (size_t K = Part * kJavaPartStatements;
         K < Statements.size() && K < (Part + 1) * kJavaPartStatements; ++K)
      Out += "    " + Statements[K] + "\n";
    Out += "  }\n";
  }
  Out += "}\n";
  return {std::move(Out), 0};
}

Written writeMap(const Records &R, const Program &P) {
  const Sorted By(R);
  Written W;
  W.Dropped = R.Comments.size();
  const unsigned Width = P.AddressBytes == 4 ? 8 : 16;
  std::string &Out = W.Text;
  Out = "\n Start" + std::string(Width + 2, ' ') +
        "Length     Name                   Class\n";
  for (size_t K = 0; K < P.Sections.size(); ++K) {
    const Program::Section &S = P.Sections[K];
    std::string Name = S.Name.empty() ? "seg" + std::to_string(K + 1) : S.Name;
    if (Name.size() < 22)
      Name.resize(22, ' ');
    Out += " " + hexDigits(K + 1, 4) + ":" +
           hexDigits(P.SectionOffsets ? 0 : S.Start, Width) + " " +
           hexDigits(S.Size, 8) + "H " + Name + " " +
           (S.Code ? "CODE" : "DATA") + "\n";
  }
  Out += "\n\n  Address         Publics by Value\n\n";
  for (const Name *N : By.Names) {
    const Program::Section *S = sectionOf(P, N->Address);
    if (!S) {
      ++W.Dropped;
      continue;
    }
    const size_t Index = S - P.Sections.data() + 1;
    Out += " " + hexDigits(Index, 4) + ":" +
           hexDigits(P.SectionOffsets ? N->Address - S->Start : N->Address,
                     Width) +
           "       " + N->Text + "\n";
  }
  return W;
}

Written writeNm(const Records &R, const Program &P) {
  const Sorted By(R);
  Written W;
  W.Dropped = R.Comments.size();
  const unsigned Width = P.AddressBytes * 2;
  std::set<uint64_t> Starts;
  for (const Function *F : By.Functions)
    Starts.insert(F->Start);
  for (const Name *N : By.Names) {
    const Program::Section *S = sectionOf(P, N->Address);
    const char Kind = Starts.count(N->Address) || (S && S->Code) ? 'T' : 'D';
    W.Text += hexDigits(N->Address, Width) + " " + Kind + " " + N->Text + "\n";
  }
  return W;
}

Written writeCSV(const Records &R) {
  const Sorted By(R);
  // One row an address: its name, and its comments joined.
  std::map<uint64_t, std::pair<std::string, std::string>> Rows;
  for (const Name *N : By.Names)
    Rows[N->Address].first = N->Text;
  for (const Comment *C : By.Comments) {
    std::string &Text = Rows[C->Address].second;
    if (!Text.empty())
      Text += "\n";
    Text += C->Text;
  }
  std::string Out = "Address,Name,Comment\n";
  for (const auto &[Address, Row] : Rows)
    Out += cHex(Address) + "," + csvField(Row.first) + "," +
           csvField(Row.second) + "\n";
  return {std::move(Out), 0};
}

} // namespace

llvm::StringRef outputFormatName(OutputFormat F) {
  switch (F) {
  case OutputFormat::IDC:
    return "idc";
  case OutputFormat::IDAPython:
    return "idapython";
  case OutputFormat::GhidraXML:
    return "ghidra-xml";
  case OutputFormat::GhidraJava:
    return "ghidra-java";
  case OutputFormat::Map:
    return "map";
  case OutputFormat::Nm:
    return "nm";
  case OutputFormat::CSV:
    return "csv";
  }
  return "";
}

std::optional<OutputFormat> outputFormatNamed(llvm::StringRef Name) {
  for (OutputFormat F :
       {OutputFormat::IDC, OutputFormat::IDAPython, OutputFormat::GhidraXML,
        OutputFormat::GhidraJava, OutputFormat::Map, OutputFormat::Nm,
        OutputFormat::CSV})
    if (outputFormatName(F) == Name)
      return F;
  return std::nullopt;
}

Written write(OutputFormat F, const Records &R, const Program &P) {
  switch (F) {
  case OutputFormat::IDC:
    return writeIDC(R, P);
  case OutputFormat::IDAPython:
    return writeIDAPython(R, P);
  case OutputFormat::GhidraXML:
    return writeGhidraXML(R, P);
  case OutputFormat::GhidraJava:
    return writeGhidraJava(R, P);
  case OutputFormat::Map:
    return writeMap(R, P);
  case OutputFormat::Nm:
    return writeNm(R, P);
  case OutputFormat::CSV:
    return writeCSV(R);
  }
  return {};
}

} // namespace neverd::interop

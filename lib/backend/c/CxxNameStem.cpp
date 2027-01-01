//===- CxxNameStem.cpp - C identifiers of C++ names in words --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads a C++ name's scopes one by one.  Microsoft's names quote what is no
/// identifier: a function that holds what the name is of (`sell'), with its
/// type in a decorated name, the number of a block in it (`2'), an unnamed
/// namespace, and what the compiler makes (`vftable').
///
//===----------------------------------------------------------------------===//

#include "CxxNameStem.h"

#include "CIdentifier.h"

#include "neverd/loader/SymbolSpelling.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <vector>

using namespace neverd;

namespace {

constexpr llvm::StringLiteral OperatorWord = "operator";

bool isNameByte(char C) { return llvm::isAlnum(C) || C == '_' || C == '$'; }

/// The length of the operator name \p Text starts with: of `operator<` in
/// `operator<<int>`, and of the word alone before a type, `new` or `delete`.
/// Zero where no operator starts there.
size_t operatorLength(llvm::StringRef Text) {
  if (!Text.starts_with(OperatorWord))
    return 0;
  const llvm::StringRef Rest = Text.drop_front(OperatorWord.size());
  if (!Rest.empty() && isNameByte(Rest.front()))
    return 0;
  size_t Length = 0;
  const auto Try = [&](llvm::StringRef Spelling) {
    if (!isNameByte(Spelling.front()) && Spelling.size() > Length &&
        Rest.starts_with(Spelling) &&
        (Rest.size() == Spelling.size() || !isNameByte(Rest[Spelling.size()])))
      Length = Spelling.size();
  };
#define NEVERD_CXX_OPERATOR(Spelling, Stem) Try(Spelling);
#include "neverd/backend/c/CxxOperatorNames.def"
  return OperatorWord.size() + Length;
}

/// Walks a name from outside to inside of its template arguments, parameter
/// lists and quotes.
class NameWalk {
public:
  explicit NameWalk(llvm::StringRef Name) : Name(Name) {}

  bool done() const { return At >= Name.size(); }
  bool outside() const { return Depth == 0; }
  size_t position() const { return At; }
  llvm::StringRef rest() const { return Name.drop_front(At); }

  /// The length of the operator name that starts here, else zero.
  size_t operatorHere() const {
    return At && isNameByte(Name[At - 1]) ? 0 : operatorLength(rest());
  }

  void skip(size_t Bytes) { At = std::min(At + Bytes, Name.size()); }

  /// Go past one character, or past an operator, whose brackets hold nothing.
  void step() {
    if (const size_t Operator = operatorHere())
      return skip(Operator);
    const char C = Name[At], Before = At ? Name[At - 1] : '\0';
    ++At;
    switch (C) {
    case '<':
    case '(':
    case '[':
    case '{':
    case '`':
      ++Depth;
      return;
    case '\'':
      // The quote that closes a name opens the one of an object:
      // `dynamic initializer for 'Count''.
      if (Before == ' ') {
        ++Depth;
        return;
      }
      break;
    case '>':
      if (Before == '-')
        return;
      break;
    case ')':
    case ']':
    case '}':
      break;
    default:
      return;
    }
    if (Depth)
      --Depth;
  }

private:
  llvm::StringRef Name;
  size_t At = 0;
  unsigned Depth = 0;
};

/// The parts of \p Name that `::` separates.
llvm::SmallVector<llvm::StringRef, 8> scopesOf(llvm::StringRef Name) {
  llvm::SmallVector<llvm::StringRef, 8> Scopes;
  size_t Start = 0;
  for (NameWalk Walk(Name); !Walk.done();) {
    if (Walk.outside() && Walk.rest().starts_with("::")) {
      Scopes.push_back(Name.slice(Start, Walk.position()));
      Walk.skip(2);
      Start = Walk.position();
      continue;
    }
    // The type a conversion operator names has scopes of its own.
    if (Walk.outside() && Walk.position() == Start &&
        Walk.operatorHere() == OperatorWord.size())
      break;
    Walk.step();
  }
  Scopes.push_back(Name.drop_front(Start));
  return Scopes;
}

/// The name of the function or object whose declaration \p Text is, as a
/// decorated name quotes it: `sell` of `int __cdecl sell(int)`.  \p Text
/// itself where it is a name, and none where it is words.
llvm::StringRef declaredName(llvm::StringRef Text, bool Object = false) {
  size_t Start = 0, End = Text.size();
  bool Parameters = false;
  for (NameWalk Walk(Text); !Walk.done(); Walk.step()) {
    if (!Walk.outside())
      continue;
    const size_t At = Walk.position();
    if (Walk.operatorHere()) {
      // The parameters follow the operator, with spaces in its name or none.
      Walk.step();
      while (!Walk.done() && !(Walk.outside() && Walk.rest().front() == '('))
        Walk.step();
      Parameters = !Walk.done();
      End = Walk.position();
      break;
    }
    if (Text[At] == ' ') {
      Start = At + 1;
    } else if (Text[At] == '(' && At > Start &&
               !Walk.rest().starts_with("(anonymous namespace)")) {
      Parameters = true;
      End = At;
      break;
    }
  }
  return Start == 0 || Parameters || Object ? Text.slice(Start, End)
                                            : llvm::StringRef();
}

/// \p Name without the type before it, which a demangler gives an instance of
/// a function template: `int f<int>` is `f<int>`.
llvm::StringRef withoutType(llvm::StringRef Name) {
  size_t Start = 0;
  for (NameWalk Walk(Name); !Walk.done(); Walk.step()) {
    if (!Walk.outside())
      continue;
    // The type of a conversion operator has spaces too, and so has what
    // follows a function's parameters: `Shop::f(int) const::Count`.
    const llvm::StringRef Rest = Walk.rest();
    if (Walk.operatorHere() ||
        (Rest.front() == '(' && Walk.position() > Start &&
         !Rest.starts_with("(anonymous namespace)")))
      break;
    if (Rest.front() == ' ')
      Start = Walk.position() + 1;
  }
  return Name.drop_front(Start);
}

using Words = std::vector<std::string>;

/// Add the scopes and the name \p Name has, and tell which member it is as
/// CxxNameStem::Member does.
char addName(llvm::StringRef Name, Words &Out);

/// Add what the quotes around \p Quoted name.
void addQuoted(llvm::StringRef Quoted, Words &Out) {
  if (Quoted == "anonymous namespace" || Quoted == "anonymous-namespace")
    return;
  // A function of C has no type that tells its name: `extern "C" main'.
  if (Quoted.consume_front("extern \"C\" ")) {
    addName(Quoted, Out);
    return;
  }
  // `dynamic initializer for 'Count'', whose object a decorated name may
  // declare: `dynamic initializer for `static int Shop::Count''.
  if (const size_t For = Quoted.find(" for "); For != llvm::StringRef::npos) {
    llvm::StringRef Object = Quoted.drop_front(For + 5);
    if ((Object.consume_front("'") || Object.consume_front("`")) &&
        Object.consume_back("'")) {
      Out.push_back(Quoted.take_front(For + 4).str());
      addName(declaredName(Object, /*Object=*/true), Out);
      return;
    }
  }
  if (const llvm::StringRef Function = declaredName(Quoted);
      !Function.empty()) {
    addName(Function, Out);
    return;
  }
  // Demanglers disagree on the words of what the compiler makes.
  llvm::SmallVector<llvm::StringRef, 8> Made;
  Quoted.split(Made, ' ');
  for (const llvm::StringRef Word : Made)
    Out.push_back(Word == "ctor"   ? "constructor"
                  : Word == "dtor" ? "destructor"
                                   : Word.str());
}

char addName(llvm::StringRef Name, Words &Out) {
  const auto Scopes = scopesOf(Name);
  std::string Class;
  char Member = '\0';
  for (size_t I = 0; I < Scopes.size(); ++I) {
    llvm::StringRef Scope = Scopes[I];
    Member = '\0';
    if (const size_t Operator = operatorLength(Scope)) {
      // Its template arguments follow an operator, but are part of a type.
      const llvm::StringRef Spelling =
          Operator == OperatorWord.size() ? Scope : Scope.take_front(Operator);
      std::string Stem = cxxOperatorStem(Spelling);
      const bool Conversion = llvm::StringRef(Stem).starts_with("to_");
      if (Conversion && isMsvcStringClass(Class))
        Stem = msvcSpecialMemberStem(MsvcConversionDecoration);
      else if (Stem.empty())
        Stem = Spelling.str();
      else if (Out.empty())
        Stem = (OperatorWord + "_" + Stem).str();
      if (Conversion)
        Member = MsvcConversionDecoration;
      else if (Spelling.drop_front(OperatorWord.size()) == "=")
        Member = MsvcAssignmentDecoration;
      Out.push_back(std::move(Stem));
      continue;
    }
    if (Scope.starts_with("`") || Scope.starts_with("<")) {
      const bool Quotes = Scope.front() == '`';
      NameWalk Walk(Scope);
      do
        Walk.step();
      while (!Walk.done() && !Walk.outside());
      const llvm::StringRef Inner =
          Scope.take_front(Walk.position()).drop_front().drop_back();
      if (Quotes)
        addQuoted(Inner, Out);
      else if (Inner != "anonymous namespace")
        Out.push_back(cxxDropAngleArgs(Inner));
      // The base a table is for, {for `Base'}, or a slot's place, {8, {flat}}.
      Out.push_back(
          cxxDropAngleArgs(Walk.rest().split(',').first.trim("{}`' ")));
      Class.clear();
      continue;
    }
    if (Scope == "(anonymous namespace)")
      continue;
    // What has no name is numbered: Clang's $_3, and 'lambda0' as LLVM reads
    // Itanium names.
    Scope.consume_front("$_");
    std::string Plain = cxxDropAngleArgs(Scope);
    if (const size_t Parameters = Plain.find('(');
        Parameters != std::string::npos && Parameters != 0)
      Plain.resize(Parameters);
    Plain = llvm::StringRef(Plain).trim('\'').str();
    if (llvm::StringRef Destroyed = Plain; Destroyed.consume_front("~")) {
      if (Class.empty())
        Out.push_back(Destroyed.str());
      Member = MsvcDestructorDecoration;
    } else if (I + 1 == Scopes.size() && !Class.empty() && Plain == Class) {
      Member = MsvcConstructorDecoration;
    }
    Out.push_back(Member ? msvcSpecialMemberStem(Member) : Plain);
    Class = std::move(Plain);
  }
  return Member;
}

std::string joined(const Words &Parts) {
  std::string Stem;
  for (const std::string &Part : Parts) {
    if (Part.empty())
      continue;
    if (!Stem.empty())
      Stem += '_';
    Stem += Part;
  }
  return Stem;
}

} // namespace

CxxNameStem neverd::cxxNameStem(llvm::StringRef Name) {
  std::string Readable;
  if (symbolScheme(Name) == SymbolScheme::Microsoft) {
    Readable = microsoftScopedName(Name);
  } else if (Name.contains("::") || Name.starts_with("`") ||
             operatorLength(Name)) {
    Readable = withoutType(readableCxxTypeName(Name)).str();
    if (Readable.front() != '`' && !operatorLength(Readable) &&
        scopesOf(Readable).size() == 1)
      return {};
  }
  if (Readable.empty())
    return {};
  Words Parts;
  CxxNameStem Stem;
  Stem.Member = addName(Readable, Parts);
  Stem.Text = joined(Parts);
  return Stem;
}

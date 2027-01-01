//===- X86SEHStates.cpp - The __try Clang takes x86 code to be in ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Tells from the text of a printed definition what Clang makes a call of
/// that may unwind, what it makes another call of, and what may raise.
//===----------------------------------------------------------------------===//

#include "X86SEHStates.h"

#include "../COFFSEHHolds.h"
#include "../COFFSEHTransfer.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSwitch.h"

#include <algorithm>
#include <iterator>
#include <limits>

namespace neverd::c_stub {

using csyntax::TokenKind;

namespace {

/// A routine or an intrinsic that Clang makes no call of a function of, and
/// the function that does the same. One by another name is no builtin to it.
struct UnwindingCall {
  llvm::StringLiteral Name;
  /// The rest of its declaration, behind the name.
  llvm::StringLiteral Result;
  llvm::StringLiteral Rest;
  /// Whether the function is one of the C library.
  bool Imported;
};

constexpr UnwindingCall UnwindingCalls[] = {
    {"memcpy", "void *",
     "(void *, const void *, __SIZE_TYPE__) __asm__(\"_memcpy\");", true},
    {"memmove", "void *",
     "(void *, const void *, __SIZE_TYPE__) __asm__(\"_memmove\");", true},
    {"memset", "void *", "(void *, int, __SIZE_TYPE__) __asm__(\"_memset\");",
     true},
    {"__builtin_memcpy", "void *",
     "(void *, const void *, __SIZE_TYPE__) __asm__(\"_memcpy\");", true},
    {"__builtin_memmove", "void *",
     "(void *, const void *, __SIZE_TYPE__) __asm__(\"_memmove\");", true},
    {"__builtin_memset", "void *",
     "(void *, int, __SIZE_TYPE__) __asm__(\"_memset\");", true},
    {"__debugbreak", "void ", "(void) { __asm__(\"int3\\n\\tret\"); }", false},
    {"__int2c", "void ", "(void) { __asm__(\"int $0x2c\\n\\tret\"); }", false},
    {"__ud2", "void ", "(void) { __asm__(\"ud2\"); }", false},
    {"__halt", "void ", "(void) { __asm__(\"hlt\\n\\tret\"); }", false},
    {"__builtin_ia32_fwait", "void ", "(void) { __asm__(\"fwait\\n\\tret\"); }",
     false},
};
static_assert(std::size(UnwindingCalls) <=
              std::numeric_limits<X86UnwindingCalls>::digits);

/// The place of \p Name in there.
std::optional<unsigned> unwindingCall(llvm::StringRef Name) {
  const auto *Found =
      llvm::find_if(UnwindingCalls, [&](const UnwindingCall &Call) {
        return Call.Name == Name;
      });
  if (Found == std::end(UnwindingCalls))
    return std::nullopt;
  return Found - std::begin(UnwindingCalls);
}

/// What goes before \p Name to make the name of its function.
llvm::StringRef unwindingPrefix(llvm::StringRef Name) {
  return Name.starts_with("_") ? "__neverd_seh" : "__neverd_seh_";
}

/// A function of the writers' own that Clang neither expands nor finds to
/// touch no memory: what begins a `__try`, and those of COFFSEHTransfer.h.
bool isWritersFunction(llvm::StringRef Name) {
  return Name == SEHHoldName || Name == "__neverd_seh_load32" ||
         Name == "__neverd_seh_save";
}

/// A name in front of a parenthesis that is no call to LLVM, or one that
/// touches no memory and raises nothing.
bool isQuietWord(llvm::StringRef Name) {
  return Name.starts_with("__builtin_bswap") ||
         Name.starts_with("__builtin_clz") ||
         Name.starts_with("__builtin_ctz") ||
         Name.starts_with("__builtin_popcount") ||
         Name.starts_with("__builtin_rotate") ||
         Name == "__builtin_unreachable" ||
         llvm::StringSwitch<bool>(Name)
             .Cases({"_Alignas", "_Alignof", "_BitInt", "__alignof__",
                     "__attribute__", "__builtin_expect", "__builtin_offsetof",
                     "__declspec", "__typeof__", "sizeof"},
                    true)
             .Cases({"__volatile__", "case", "do", "else", "for", "if",
                     "return", "switch", "volatile", "while"},
                    true)
             .Default(false);
}

/// A word that a value may follow, so that a `*` behind it reads memory.
bool precedesValue(llvm::StringRef Word) {
  return llvm::StringSwitch<bool>(Word)
      .Cases({"case", "do", "else", "goto", "return", "sizeof"}, true)
      .Default(false);
}

bool isAssembly(llvm::StringRef Word) {
  return Word == "__asm__" || Word == "__asm" || Word == "asm";
}

/// A word of a declaration that does not say what the type is.
bool isQualifier(llvm::StringRef Word) {
  return llvm::StringSwitch<bool>(Word)
      .Cases({"__restrict", "__unaligned", "const", "extern", "register",
              "static", "volatile"},
             true)
      .Default(false);
}

/// A type of the language, of its headers or of the writers that is a number
/// or a vector of them.
bool isNumberType(llvm::StringRef Word) {
  if ((Word.starts_with("int") || Word.starts_with("uint")) &&
      Word.ends_with("_t"))
    return true;
  return llvm::StringSwitch<bool>(Word)
      .Cases({"_BitInt", "_Bool", "__int128", "__int16", "__int32", "__int64",
              "__int8", "bool", "char", "double", "float", "int", "long",
              "short", "signed", "unsigned", "void"},
             true)
      .Cases({"char16_t", "char32_t", "ptrdiff_t", "size_t", "wchar_t"}, true)
      .Cases({"_BYTE", "_DOUBLE", "_DWORD", "_FLOAT", "_OWORD", "_QWORD",
              "_SBYTE", "_SDWORD", "_SQWORD", "_SWORD", "_WORD"},
             true)
      .Cases({"__m128", "__m128d", "__m128i", "__m64"}, true)
      .Default(false);
}

} // namespace

std::string x86UnwindingCalls(X86UnwindingCalls Calls) {
  std::string Functions, Others;
  for (const auto &[Index, Call] : llvm::enumerate(UnwindingCalls)) {
    if (!(Calls >> Index & 1))
      continue;
    const std::string Name = (unwindingPrefix(Call.Name) + Call.Name).str();
    Functions +=
        (Call.Imported ? "extern " + Call.Result + "__cdecl " + Name + Call.Rest
                       : "__attribute__((naked)) __neverd_seh_keeps static " +
                             Call.Result + Name + Call.Rest)
            .str() +
        "\n";
    Others += "#define " + Name + " " + Call.Name.str() + "\n";
  }
  return "/* In a __try Clang guards a call of a function, but no intrinsic. "
         "*/\n#ifdef __neverd_seh_keeps\n" +
         Functions + "#else\n" + Others + "#endif\n\n";
}

X86SEHStates::X86SEHStates(llvm::ArrayRef<Token> Tokens,
                           llvm::ArrayRef<size_t> Close,
                           const llvm::StringSet<> *Routines)
    : Tokens(Tokens), Close(Close), Routines(Routines) {
  // A declared name stands between its type and the end of its declarator.
  const auto OfType = [&](size_t At) {
    return Tokens[At].Kind == TokenKind::Identifier || isPunctuator(At, "*");
  };
  for (size_t At = 1; At + 1 < Tokens.size(); ++At) {
    if (Tokens[At].Kind != TokenKind::Identifier ||
        !(isPunctuator(At + 1, ";") || isPunctuator(At + 1, ",") ||
          isPunctuator(At + 1, ")") || isPunctuator(At + 1, "[") ||
          isPunctuator(At + 1, "=")))
      continue;
    // `struct { ... } x;`
    if (isPunctuator(At - 1, "}"))
      Declared.insert(Tokens[At].Text);
    if (!OfType(At - 1))
      continue;
    // `T *const x = (T *)(((uintptr_t)__neverd_frame + 15) & ...);`
    if (At > 1 && Tokens[At - 1].is(TokenKind::Identifier, "const") &&
        isPunctuator(At - 2, "*"))
      for (size_t I = At + 1; I < Tokens.size() && !isPunctuator(I, ";"); ++I)
        if (Tokens[I].is(TokenKind::Identifier, Win32AlignedStorage))
          OwnPointer = Tokens[At].Text;
    size_t Begin = At;
    while (Begin && OfType(Begin - 1))
      --Begin;
    // `*x` is a value.
    if (Tokens[Begin].Kind != TokenKind::Identifier ||
        precedesValue(Tokens[Begin].Text))
      continue;
    const bool Scalar = isScalarType(Begin, At);
    const auto [Name, New] = Scalars.try_emplace(Tokens[At].Text, Scalar);
    Name->second = Scalar && (New || Name->second);
    Declared.insert(Tokens[At].Text);
  }
}

bool X86SEHStates::allowsAssembly(llvm::ArrayRef<Token> Tokens) {
  return llvm::none_of(Tokens, [](const Token &T) {
    return T.is(TokenKind::Identifier, "__finally");
  });
}

bool X86SEHStates::isScalarType(size_t Begin, size_t End) const {
  bool Number = false;
  bool Named = false;
  for (size_t At = Begin; At < End; ++At) {
    if (isPunctuator(At, "*"))
      return true;
    if (Tokens[At].Kind != TokenKind::Identifier)
      return false;
    const llvm::StringRef Word = Tokens[At].Text;
    // The word behind `enum` is its name.
    if (Word == "enum")
      return true;
    if (isNumberType(Word))
      Number = true;
    else if (!isQualifier(Word))
      Named = true;
  }
  return Number && !Named;
}

bool X86SEHStates::isScalar(size_t Begin, size_t End) const {
  if (Begin >= End)
    return false;
  // Of `a, b` and `x ? a : b` the last value tells.
  for (size_t At = Begin; At < End; ++At) {
    if (isPunctuator(At, ",") || isPunctuator(At, ":"))
      return isScalar(At + 1, End);
    At = std::max(At, Close[At]);
  }
  const Token &First = Tokens[Begin];
  if (First.Kind != TokenKind::Punctuator &&
      First.Kind != TokenKind::Identifier)
    return true;
  // What an operation computes is a number. A path leads to anything.
  for (size_t At = std::max(Begin, Close[Begin]) + 1; At < End; ++At) {
    if (isPunctuator(At, "="))
      return false;
    if (Close[At])
      At = Close[At];
    else if (Tokens[At].Kind == TokenKind::Punctuator &&
             !isPunctuator(At, ".") && !isPunctuator(At, "->"))
      return true;
  }
  // A name, or the last member of a path.
  const auto Name = Scalars.find(Tokens[End - 1].Text);
  const bool Known = Name != Scalars.end() && Name->second;
  if (isPunctuator(Begin, "("))
    return Close[Begin] + 1 == End
               ? isScalar(Begin + 1, Close[Begin])
               : Known || isScalarType(Begin + 1, Close[Begin]);
  // `*(uint32_t *)x`: the type without its last `*`.
  if (isPunctuator(Begin, "*"))
    return isPunctuator(Begin + 1, "(") &&
           isPunctuator(Close[Begin + 1] - 1, "*") &&
           isScalarType(Begin + 2, Close[Begin + 1] - 1);
  return First.Kind == TokenKind::Punctuator || Known;
}

bool X86SEHStates::mayCopyRecord(size_t Begin, size_t End) const {
  for (size_t At = Begin; At < End; ++At) {
    if (isPunctuator(At, "=")) {
      size_t Value = At + 1;
      while (Value < End && !isPunctuator(Value, ","))
        Value = std::max(Value, Close[Value]) + 1;
      if (!isScalar(Begin, At) && !isScalar(At + 1, Value))
        return true;
    } else if (Close[At]) {
      if (mayCopyRecord(At + 1, Close[At]))
        return true;
      At = Close[At];
    }
  }
  return false;
}

bool X86SEHStates::isCast(size_t Open) const {
  const size_t Last = Close[Open];
  // No value ends with a `*`. One in the middle multiplies.
  return isPunctuator(Last - 1, "*") ||
         (llvm::all_of(
              Tokens.slice(Open + 1, Last - Open - 1),
              [](const Token &T) { return T.Kind == TokenKind::Identifier; }) &&
          isScalarType(Open + 1, Last));
}

size_t X86SEHStates::ownAddressAt(size_t At) const {
  while (isPunctuator(At, "(") && isCast(At))
    At = Close[At] + 1;
  if (isPunctuator(At, "(")) {
    size_t End = ownAddressAt(At + 1);
    while (End && (isPunctuator(End, "+") || isPunctuator(End, "-")) &&
           Tokens[End + 1].Kind == TokenKind::Number)
      End += 2;
    return End == Close[At] ? End + 1 : 0;
  }
  if (isOwnPointer(At))
    return isPunctuator(At + 1, "->") ? 0 : At + 1;
  if (!isPunctuator(At, "&"))
    return 0;
  // `&x`, `&frame0->x`, `&(*frame0)`.
  if (isOwnPointer(At + 1) && isPunctuator(At + 2, "->"))
    At += 4;
  else if (isPunctuator(At + 1, "(") && isPunctuator(At + 2, "*") &&
           isOwnPointer(At + 3) && Close[At + 1] == At + 4)
    At += 5;
  else if (Declared.contains(Tokens[At + 1].Text))
    At += 2;
  else
    return 0;
  while (isPunctuator(At, "."))
    At += 2;
  return At;
}

size_t X86SEHStates::assemblyAt(size_t At) const {
  size_t Open = At + 1;
  if (Tokens[Open].is(TokenKind::Identifier, "volatile") ||
      Tokens[Open].is(TokenKind::Identifier, "__volatile__"))
    ++Open;
  return isPunctuator(Open, "(") ? Open : 0;
}

unsigned X86SEHStates::assemblyParts(size_t Open) const {
  unsigned Colons = 0;
  for (size_t At = Open + 1; At < Close[Open]; ++At) {
    if (Close[At])
      At = Close[At];
    else if (isPunctuator(At, ":"))
      ++Colons;
  }
  return Colons;
}

bool X86SEHStates::canUnwind(size_t Open) const {
  // In the text of one without any part a `%` stands for itself.
  return assemblyParts(Open) ||
         llvm::none_of(Tokens.slice(Open, Close[Open] - Open),
                       [](const Token &T) { return T.Text.contains('%'); });
}

std::optional<X86SEHStates::Callee> X86SEHStates::calleeAt(size_t At) const {
  if (Tokens[At].Kind != TokenKind::Identifier || !isPunctuator(At + 1, "("))
    return std::nullopt;
  const llvm::StringRef Name = Tokens[At].Text;
  if (isQuietWord(Name))
    return Callee::Word;
  // `T (*)(int)`, `T (__stdcall *)(int)`.
  const size_t Last = Close[At + 1];
  if (isPunctuator(Last - 1, "*") && isPunctuator(Last + 1, "("))
    return Callee::Word;
  if (unwindingCall(Name))
    return Callee::Unwinding;
  if (isWritersFunction(Name))
    return Callee::Writers;
  return isKeptRoutine(Name, Routines) ? Callee::Function : Callee::Other;
}

bool X86SEHStates::declares(size_t At) const {
  if (Tokens[At].Kind != TokenKind::Identifier)
    return false;
  const llvm::StringRef Word = Tokens[At].Text;
  if (isAssembly(Word) || precedesValue(Word))
    return false;
  if (isNumberType(Word) || isQualifier(Word) || Word == "_Alignas" ||
      Word == "__attribute__" || Word == "__declspec" || Word == "enum" ||
      Word == "struct" || Word == "typedef" || Word == "union" ||
      Tokens[At + 1].Kind == TokenKind::Identifier)
    return true;
  // `T (*x)(int);`, `T *x;`.
  size_t Next = At + 1;
  if (isPunctuator(Next, "("))
    return isPunctuator(Next + 1, "*") && isPunctuator(Close[Next] + 1, "(");
  while (isPunctuator(Next, "*"))
    ++Next;
  return Next > At + 1 && Tokens[Next].Kind == TokenKind::Identifier &&
         (isPunctuator(Next + 1, ";") || isPunctuator(Next + 1, "=") ||
          isPunctuator(Next + 1, "[") || isPunctuator(Next + 1, ","));
}

bool X86SEHStates::mayRaise(size_t Begin, size_t End, bool InTry) const {
  // The `->` of an access to what the definition declares.
  size_t Own = 0;
  for (size_t At = Begin; At < End; ++At) {
    const Token &T = Tokens[At];
    if (isOwnPointer(At) && isPunctuator(At + 1, "->"))
      Own = At + 1;
    if (const auto Called = calleeAt(At)) {
      if (*Called == Callee::Function || *Called == Callee::Other ||
          (*Called == Callee::Unwinding && !InTry))
        return true;
      continue;
    }
    if (T.Kind != TokenKind::Punctuator || (Own && At == Own))
      continue;
    if (T.Text == "[" || T.Text == "->" || T.Text == "/" || T.Text == "%" ||
        T.Text == "/=" || T.Text == "%=")
      return true;
    if (T.Text == "(" && isPunctuator(Close[At] + 1, "->") &&
        ownAddressAt(At) == Close[At] + 1)
      Own = Close[At] + 1;
    // A call through a pointer.
    if (T.Text == "(" && isPunctuator(Close[At] + 1, "(") && !isCast(At))
      return true;
    if (T.Text != "*" || isPunctuator(At + 1, ")") ||
        isPunctuator(At + 1, "*") || isPunctuator(At + 1, ","))
      continue;
    // Behind a value it multiplies.
    const bool Multiplies =
        At > Begin && Tokens[At - 1].Kind != TokenKind::Punctuator;
    if (!Multiplies && !ownAddressAt(At + 1))
      return true;
  }
  return false;
}

X86SEHStates::Effect X86SEHStates::effectOf(size_t Begin, size_t End) const {
  bool Calls = false;
  // Whether some of it may be passed over.
  bool Chooses = false;
  for (size_t At = Begin; At < End; ++At) {
    // The members of a type.
    if (Tokens[At].is(TokenKind::Identifier, "struct") ||
        Tokens[At].is(TokenKind::Identifier, "union")) {
      while (Tokens[At + 1].Kind == TokenKind::Identifier)
        ++At;
      if (isPunctuator(At + 1, "(") && Tokens[At].Text == "__attribute__")
        At = Close[At + 1];
      while (Tokens[At + 1].Kind == TokenKind::Identifier)
        ++At;
      if (isPunctuator(At + 1, "{"))
        At = Close[At + 1];
      continue;
    }
    // A variable of a block, or a value that is built in memory.
    if (isPunctuator(At, "{"))
      return Effect::Loses;
    Chooses |= isPunctuator(At, "?") || isPunctuator(At, "&&") ||
               isPunctuator(At, "||");
    if (Tokens[At].Kind == TokenKind::Identifier &&
        isAssembly(Tokens[At].Text)) {
      if (raisingInstruction(At)) {
        Calls = true;
        At = Close[At + 1];
        continue;
      }
      const size_t Open = assemblyAt(At);
      if (!Open || !canUnwind(Open))
        return Effect::Loses;
      Calls = true;
      At = Close[Open];
    } else if (const auto Called = calleeAt(At)) {
      if (*Called == Callee::Other)
        return Effect::Loses;
      Calls |= *Called == Callee::Writers || *Called == Callee::Unwinding;
    }
  }
  if (mayCopyRecord(Begin, End))
    return Effect::Loses;
  return Calls && !Chooses ? Effect::Sets : Effect::None;
}

std::optional<std::string> X86SEHStates::raisingInstruction(size_t At) const {
  if (!isPunctuator(At + 1, "{"))
    return std::nullopt;
  const size_t Last = Close[At + 1];
  const size_t First = At + 2;
  if (First == Last || Tokens[First].Kind != TokenKind::Identifier)
    return std::nullopt;
  const llvm::StringRef Name = Tokens[First].Text;
  if (First + 1 == Last)
    return llvm::StringSwitch<std::optional<std::string>>(Name)
        .Cases({"cli", "clts", "fwait", "hlt", "invd", "sti", "wbinvd"},
               Name.str())
        .Default(std::nullopt);
  // `int 2Dh`, `_emit 0xf1`.
  if (First + 2 != Last || Tokens[First + 1].Kind != TokenKind::Number)
    return std::nullopt;
  llvm::StringRef Number = Tokens[First + 1].Text;
  uint8_t Value = 0;
  if (Number.consume_back_insensitive("h") ? Number.getAsInteger(16, Value)
                                           : Number.getAsInteger(0, Value))
    return std::nullopt;
  if (Name == "int")
    return "int $" + std::to_string(Value);
  if (Name == "_emit" && Value == 0xf1)
    return ".byte 0xf1";
  return std::nullopt;
}

X86UnwindingCalls X86SEHStates::makeUnwinding(
    size_t Begin, size_t End,
    llvm::function_ref<void(size_t, const llvm::Twine &)> Insert) const {
  X86UnwindingCalls Calls = 0;
  for (size_t At = Begin; At < End; ++At) {
    if (Tokens[At].Kind != TokenKind::Identifier)
      continue;
    const llvm::StringRef Name = Tokens[At].Text;
    if (isAssembly(Name)) {
      const size_t Open = assemblyAt(At);
      if (!Open || !canUnwind(Open))
        continue;
      const size_t Last = Close[Open];
      if (llvm::any_of(Tokens.slice(Open, Last - Open),
                       [](const Token &T) { return T.Text == "\"unwind\""; }))
        continue;
      const unsigned Parts = assemblyParts(Open);
      const bool Alone = Parts < 3 || isPunctuator(Last - 1, ":");
      Insert(Tokens[Last].Offset,
             llvm::StringRef(" : : :").take_back(2 * (3 - Parts)) +
                 (Alone ? " " : ", ") + "\"unwind\"");
    } else if (calleeAt(At) == Callee::Unwinding) {
      Insert(Tokens[At].Offset, unwindingPrefix(Name));
      Calls |= X86UnwindingCalls{1} << *unwindingCall(Name);
    }
  }
  return Calls;
}

} // namespace neverd::c_stub

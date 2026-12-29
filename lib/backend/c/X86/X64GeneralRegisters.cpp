//===- X64GeneralRegisters.cpp - C without vector registers ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Tells from the text of a printed definition whether Clang may compile it
/// with general registers alone.
//===----------------------------------------------------------------------===//

#include "X64GeneralRegisters.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/StringSwitch.h"

using namespace neverd;
using csyntax::Token;
using csyntax::TokenKind;

namespace {

/// What the C writers spell with a name of the compiler's or of their own,
/// where a function may not use a vector register either. Each is compiled
/// in one so by the supported versions of Clang; what they refuse is an
/// intrinsic their headers define as a function to expand, as __readmsr and
/// _fxsave are.
const llvm::StringSet<> &scalarNames() {
  static const llvm::StringSet<> Names{
      // Words of the language.
      "_Alignas", "_Alignof", "_BitInt", "_Static_assert", "__alignof__",
      "__asm__", "__attribute__", "__declspec", "__except", "__extension__",
      "__typeof__", "__volatile__",
      // Builtins.
      "__atomic_compare_exchange_n", "__atomic_exchange_n",
      "__atomic_fetch_add", "__atomic_fetch_and", "__atomic_fetch_or",
      "__atomic_fetch_sub", "__atomic_fetch_xor", "__atomic_load_n",
      "__atomic_signal_fence", "__atomic_store_n", "__atomic_thread_fence",
      "__builtin_add_overflow", "__builtin_alloca", "__builtin_bit_cast",
      "__builtin_bswap16", "__builtin_bswap32", "__builtin_bswap64",
      "__builtin_choose_expr", "__builtin_clz", "__builtin_clzll",
      "__builtin_ctz", "__builtin_ctzll", "__builtin_expect",
      "__builtin_frame_address", "__builtin_memcpy", "__builtin_memmove",
      "__builtin_memset", "__builtin_offsetof", "__builtin_popcount",
      "__builtin_popcountll", "__builtin_return_address",
      "__builtin_rotateleft16", "__builtin_rotateleft32",
      "__builtin_rotateleft64", "__builtin_rotateleft8",
      "__builtin_sub_overflow", "__builtin_trap", "__builtin_unreachable",
      // Intrinsics of Microsoft's compiler.
      "_ReadWriteBarrier", "__cpuid", "__cpuidex", "__debugbreak", "__fastfail",
      "__rdtsc", "__readcr0", "__readcr4", "__readcr8", "__readgsbyte",
      "__readgsdword", "__readgsqword", "__readgsword", "__sidt", "__writecr0",
      "__writecr8", "__writegsbyte", "__writegsdword", "__writegsqword",
      "__writegsword", "__writemsr", "_disable", "_enable", "_m_prefetchw",
      "_mm_pause", "_mm_prefetch",
      // The writers' own.
      "NEVERD_WIN64_CALL_STACK_U64", "__neverd_seh_edge", "__neverd_seh_hold",
      "__neverd_seh_restore", "__neverd_seh_save", "neverd_clz32",
      "neverd_clz64", "neverd_divide_error", "neverd_mem_load_gs_i16",
      "neverd_mem_load_gs_i32", "neverd_mem_load_gs_i64",
      "neverd_mem_load_gs_i8", "neverd_mem_store_gs_i16",
      "neverd_mem_store_gs_i32", "neverd_mem_store_gs_i64",
      "neverd_mem_store_gs_i8", "neverd_stack_allocation_size"};
  return Names;
}

/// Whether \p Name is one of LLVM C's helpers for an operation on integers,
/// as neverd_llvm_umin_i64 is.
bool isIntegerHelper(llvm::StringRef Name) {
  if (!Name.consume_front("neverd_llvm_"))
    return false;
  const auto [Operation, Width] = Name.rsplit('_');
  return (Width == "i8" || Width == "i16" || Width == "i32" ||
          Width == "i64") &&
         llvm::StringSwitch<bool>(Operation)
             .Cases({"fshl", "fshr", "smax", "smin", "umax", "umin"}, true)
             .Cases({"sadd_sat", "ssub_sat", "uadd_sat", "usub_sat"}, true)
             .Default(false);
}

/// Whether \p Word is a type of floating-point numbers or of vectors, or
/// makes one.
bool namesVectorOrFloating(llvm::StringRef Word) {
  if (llvm::StringSwitch<bool>(Word)
          .Cases({"double", "float", "_Complex", "_Float16", "_Float32"}, true)
          .Cases({"_Float64", "_Float128", "__float80", "__float128"}, true)
          .Cases({"__fp16", "ext_vector_type", "vector_size"}, true)
          .Default(false))
    return true;
  return Word.size() > 3 && llvm::isDigit(Word[3]) &&
         (Word.starts_with("__m") || Word.starts_with("__v"));
}

/// Finds the divisions of integers wider than a register. The routine that
/// does one returns its result in XMM0.
class WideDivisions {
public:
  explicit WideDivisions(llvm::ArrayRef<Token> Tokens) : Tokens(Tokens) {}

  /// Take the token at \p I, the next one. Returns whether it ends a statement
  /// that has such a division.
  bool take(size_t I) {
    const Token &T = Tokens[I];
    if (T.Kind == TokenKind::Identifier) {
      if (isWide(I)) {
        Wide = true;
        Declares |= standsBeforeAName(I);
      } else {
        Wide |= Names.contains(T.Text);
        if (Declares)
          Names.insert(T.Text);
      }
      return false;
    }
    if (T.Kind != TokenKind::Punctuator)
      return false;
    Divides |= llvm::StringSwitch<bool>(T.Text)
                   .Cases({"/", "%", "/=", "%="}, true)
                   .Default(false);
    if (T.Text != ";" && T.Text != "{" && T.Text != "}")
      return false;
    const bool Found = Wide && Divides;
    Wide = Declares = Divides = false;
    return Found;
  }

private:
  /// Whether the word at \p I is a type of such integers.
  bool isWide(size_t I) const {
    if (Tokens[I].Text != "_BitInt")
      return Tokens[I].Text.contains("int128");
    unsigned Width = 0;
    return I + 2 >= Tokens.size() ||
           Tokens[I + 2].Text.getAsInteger(0, Width) || Width > 64;
  }
  /// Whether the type at \p I declares a name, where a cast is one in
  /// parentheses.
  bool standsBeforeAName(size_t I) const {
    I += Tokens[I].Text == "_BitInt" ? 4 : 1;
    while (I < Tokens.size() && Tokens[I].isPunctuator("*"))
      ++I;
    return I < Tokens.size() && Tokens[I].Kind == TokenKind::Identifier;
  }

  llvm::ArrayRef<Token> Tokens;
  /// What is declared beside such a type.
  llvm::StringSet<> Names;
  bool Wide = false, Declares = false, Divides = false;
};

bool isFloatingNumber(llvm::StringRef Number) {
  return Number.starts_with_insensitive("0x")
             ? Number.find_first_of(".pP") != llvm::StringRef::npos
             : Number.find_first_of(".eE") != llvm::StringRef::npos;
}

/// Whether the literal \p Text of an assembly statement, which is an
/// operand's constraint or else its template or a clobber, asks for a vector
/// or an x87 register.
bool needsOtherRegister(llvm::StringRef Text, bool Constraint) {
  return Constraint ? Text.find_first_of("Yftuvxy") != llvm::StringRef::npos
                    : Text.contains("mm") || Text.contains("st(") ||
                          Text.contains("%st") || Text == "\"st\"";
}

} // namespace

bool neverd::c_stub::fitsGeneralRegisters(
    llvm::ArrayRef<Token> Tokens,
    llvm::function_ref<bool(llvm::StringRef)> IsRoutine) {
  // How deep in parentheses a token is, and from where on it is in those of
  // an assembly statement, or of a macro that picks what its compiler knows
  // among several spellings of one instruction.
  unsigned Depth = 0;
  std::optional<unsigned> Assembly, Choice;
  WideDivisions Divisions(Tokens);
  for (size_t I = 0; I < Tokens.size(); ++I) {
    const Token &T = Tokens[I];
    if (Divisions.take(I))
      return false;
    const bool Called =
        I + 1 < Tokens.size() && Tokens[I + 1].isPunctuator("(");
    switch (T.Kind) {
    case TokenKind::Punctuator:
      if (T.Text == "(") {
        ++Depth;
      } else if (T.Text == ")") {
        if (Depth)
          --Depth;
        if (Assembly && Depth == *Assembly)
          Assembly.reset();
        if (Choice && Depth == *Choice)
          Choice.reset();
      }
      break;
    case TokenKind::Number:
      if (isFloatingNumber(T.Text))
        return false;
      break;
    case TokenKind::String:
      if (Assembly && needsOtherRegister(T.Text, Called))
        return false;
      break;
    case TokenKind::Identifier: {
      if (namesVectorOrFloating(T.Text))
        return false;
      if (T.Text == "__asm__" && !Assembly)
        Assembly = Depth;
      if (!Called || Choice)
        break;
      if (T.Text.starts_with("NEVERD_X86_")) {
        Choice = Depth;
        break;
      }
      // The attribute that names the instructions a definition needs.
      if (T.Text == "target")
        return false;
      const bool Reserved = T.Text.starts_with("_") ||
                            T.Text.starts_with("neverd_") ||
                            T.Text.starts_with("NEVERD_");
      if (Reserved && !scalarNames().contains(T.Text) &&
          !isIntegerHelper(T.Text) && !IsRoutine(T.Text))
        return false;
      break;
    }
    default:
      break;
    }
  }
  return true;
}

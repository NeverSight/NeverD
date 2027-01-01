//===- X86SEHStates.h - The __try Clang takes x86 code to be in -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// On 32-bit x86 the runtime finds the handler of an exception by a number in
/// the frame, which tells the `__try` the code is in. Microsoft's compiler
/// writes it where a `__try` begins and where it ends. Clang writes it where
/// one begins and before what LLVM has as a call that touches memory, and
/// takes such a call to be in no `__try` unless it may unwind. A call of a
/// function in a `__try` may. An inline assembly may not, nor may an
/// intrinsic, a copy of a record or the beginning and the end of a variable's
/// life. So
///
/// - behind the end of a `__try` the code is still in it, up to the next call:
///   a fault there runs its handler. So is what a `__finally` runs behind the
///   end of its `__try`, which Clang may expand there;
/// - behind an inline assembly the code of a `__try` is in none, and what the
///   assembly itself raises finds no handler either;
/// - a function that Clang finds to touch no memory leaves the number alone,
///   and a division in it may raise;
/// - where a way comes from a loop that calls nothing, or from a handler,
///   Clang does not know the number, and writes the one of the next call
///   before the block that has it (X86WinEHState hoists the store). What
///   stands before the call in the block runs with that.
///
/// `__neverd_seh_edge()` (COFFSEHHolds.h) is an assembly that may unwind, so
/// the number is right behind it. Where Clang cannot compile an assembly the
/// call that begins a `__try` takes its place. This tells from the text of a
/// definition what makes the number wrong, and what needs it right.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_X86_X86SEHSTATES_H
#define NEVERD_LIB_BACKEND_C_X86_X86SEHSTATES_H

#include "../dialect/CSyntax.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/Twine.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_stub {

/// The functions that stand for what Clang has as no call and that may raise,
/// one bit for each. X86SEHStates::makeUnwinding calls them.
using X86UnwindingCalls = uint32_t;

/// Print the functions \p Calls, behind SEHHoldSupport.
std::string x86UnwindingCalls(X86UnwindingCalls Calls);

/// Reads the pieces of one printed definition.
class X86SEHStates {
public:
  /// What a piece of C in a `__try` does to the number.
  enum class Effect : uint8_t { None, Sets, Loses };

  /// \p Tokens are those of the definition and end with an End token.
  /// \p Close has for each opening bracket its closing one. \p Routines, if
  /// known, are the names of the routines the definition calls.
  X86SEHStates(llvm::ArrayRef<csyntax::Token> Tokens,
               llvm::ArrayRef<size_t> Close, const llvm::StringSet<> *Routines);

  /// Whether the definition that \p Tokens are of may have an inline
  /// assembly. Where a function hands its frame to a `__finally` and the frame
  /// is aligned, up to Clang 23 any assembly in it may make it fail to compile
  /// ("Interference usage of base pointer/frame pointer").
  static bool allowsAssembly(llvm::ArrayRef<csyntax::Token> Tokens);

  /// Whether the statement at \p At declares something.
  bool declares(size_t At) const;
  /// Whether the tokens from \p Begin to \p End may raise an exception that
  /// finds the number the code before them left. A called function may: Clang
  /// need not write one for it, and may expand it outside a `__try`. What
  /// makeUnwinding makes a call of in a `__try`, where \p InTry, may not.
  bool mayRaise(size_t Begin, size_t End, bool InTry) const;
  /// What those of a `__try` do to it, once makeUnwinding has made calls of
  /// what it can.
  Effect effectOf(size_t Begin, size_t End) const;
  /// Tell \p Insert the text to put before some of them, by its byte in the
  /// definition, that makes a call that may unwind of an inline assembly and
  /// of an intrinsic that may raise. \returns the functions that then stand
  /// for the intrinsics.
  X86UnwindingCalls makeUnwinding(
      size_t Begin, size_t End,
      llvm::function_ref<void(size_t, const llvm::Twine &)> Insert) const;
  /// The end of the operand at \p At where it is an address in a variable that
  /// the definition declares, a fixed distance from its start, or 0. An index
  /// or a `->` may follow, and raise by itself.
  size_t ownAddressAt(size_t At) const;
  /// Whether \p At names the pointer to the storage of win32AlignedStorage.
  bool isOwnPointer(size_t At) const {
    return !OwnPointer.empty() && Tokens[At].Text == OwnPointer;
  }
  /// The one instruction of Microsoft's assembly block at \p At, in the form
  /// other compilers read, where it may raise and writes nothing the compiler
  /// has to know of. Clang can mark no such block that it may unwind.
  std::optional<std::string> raisingInstruction(size_t At) const;

private:
  using Token = csyntax::Token;
  /// What a name before a parenthesis is.
  enum class Callee : uint8_t {
    /// No call, or one that touches no memory and raises nothing.
    Word,
    /// A function of the writers' own that Clang writes the number for.
    Writers,
    /// A function, which stays a call in a `__try`. It may touch no memory.
    Function,
    /// What makeUnwinding makes a call of that Clang knows nothing about.
    Unwinding,
    /// Anything else. It may become any code.
    Other
  };

  bool isPunctuator(size_t At, llvm::StringRef Spelling) const {
    return Tokens[At].isPunctuator(Spelling);
  }
  /// What is called at \p At. None where nothing is.
  std::optional<Callee> calleeAt(size_t At) const;
  /// The parenthesis of the inline assembly that begins at \p At, or 0 where
  /// it is one in another form, or the name of something in the object file.
  size_t assemblyAt(size_t At) const;
  /// The colons between the parts of the one with the parenthesis \p Open.
  unsigned assemblyParts(size_t Open) const;
  /// Whether that one stays what it is with a mark that it may unwind.
  bool canUnwind(size_t Open) const;
  /// Whether the type from \p Begin to \p End is a number or a pointer.
  bool isScalarType(size_t Begin, size_t End) const;
  /// Whether the value from \p Begin to \p End is for certain no record.
  bool isScalar(size_t Begin, size_t End) const;
  /// Whether those of a statement may copy a record.
  bool mayCopyRecord(size_t Begin, size_t End) const;
  /// Whether the parenthesis at \p Open, with a value behind it, is a cast.
  bool isCast(size_t Open) const;

  llvm::ArrayRef<Token> Tokens;
  llvm::ArrayRef<size_t> Close;
  const llvm::StringSet<> *Routines;
  /// The names the definition declares, and whether each is a number or a
  /// pointer wherever it does.
  llvm::StringMap<bool> Scalars;
  /// The names of its variables, and of the members of its records.
  llvm::StringSet<> Declared;
  /// The pointer to the storage of win32AlignedStorage, where it has one.
  llvm::StringRef OwnPointer;
};

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_X86_X86SEHSTATES_H

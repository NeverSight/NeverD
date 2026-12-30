//===- COFFSEHHolds.h - Keeping values over a faulting __try ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// How the C for Clang keeps in memory what an `__except` needs from before
/// its `__try` (COFFSEHFaults.h says when it has to).
///
/// `__neverd_seh_hold()` begins such a `__try`. It is a call that keeps no
/// register and that the handler may be entered from, so all the handler
/// needs is in memory from there on. It stays there only as far as some way
/// leads on to the handler: Clang puts something else in its place behind the
/// last one. The end of the `__try` and each call in it are such ways, a jump
/// is none. `__neverd_seh_edge()` is one without an instruction. One stands
/// before every jump out of the `__try` and every jump back, before what
/// control never comes back from, and first in every loop: whatever faults in
/// the `__try` has one of these ahead of it.
///
/// A writer prints the hold. Where the edges go the text of the finished
/// definition tells: it is what the compiler reads.
///
/// On 32-bit x86 an edge also tells the runtime which `__try` the code is in
/// (X86/X86SEHStates.h), and there every definition with a `__try` may need
/// some.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_COFFSEHHOLDS_H
#define NEVERD_LIB_BACKEND_C_COFFSEHHOLDS_H

#include "COFFSEHFaults.h"
#include "X86/X86SEHStates.h"
#include "dialect/CSyntax.h"

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace neverd::c_stub {

/// The statement that begins a `__try` whose handler needs values kept, and
/// the function it calls.
inline constexpr llvm::StringLiteral SEHHold = "__neverd_seh_hold();\n";
inline constexpr llvm::StringLiteral SEHHoldName = "__neverd_seh_hold";

/// Whether \p Word is a macro of the ones below that stands before a
/// definition, for attributes of it.
inline bool isSEHHoldAttribute(llvm::StringRef Word) {
  return Word == "__neverd_seh_held" || Word == "__neverd_seh_general" ||
         Word == "__neverd_seh_keeps";
}

/// What the names above mean to each compiler, before the first definition
/// with a hold. Only Clang needs them; one that cannot make a call keep no
/// register leaves the whole definition unoptimized instead.
inline constexpr llvm::StringLiteral SEHHoldSupport =
    R"c(/* What an __except needs from before its __try is in memory from the hold on
   and up to the last edge, where a fault finds it. */
#if defined(__clang__) && defined(_MSC_VER)
#if defined(_M_IX86)
#define __neverd_seh_keeps __attribute__((noinline, optnone, unused))
#elif (defined(_M_X64) && !defined(_M_ARM64EC)) || defined(_M_ARM64)
#if __has_attribute(preserve_none)
#define __neverd_seh_keeps __attribute__((noinline, optnone, unused, preserve_none))
#endif
#endif
#endif
#ifdef __neverd_seh_keeps
__neverd_seh_keeps static void __neverd_seh_hold(void) {}
#define __neverd_seh_edge() ({ __asm__ volatile("" ::: "unwind"); })
#define __neverd_seh_held __declspec(noinline)
#else
#define __neverd_seh_hold() ((void)0)
#define __neverd_seh_edge() ((void)0)
#if defined(__clang__) && defined(_MSC_VER)
#define __neverd_seh_held __attribute__((optnone))
#else
#define __neverd_seh_held __declspec(noinline)
#endif
#endif
/* The hold keeps no vector register either: a function that computes with
   none need not save them for its caller. */
#if defined(__neverd_seh_keeps) && defined(_M_X64)
#define __neverd_seh_general __attribute__((target("general-regs-only")))
#else
#define __neverd_seh_general
#endif

)c";

/// The writers' own names that a definition says, which are declared before
/// it.
struct SEHHoldNames {
  /// Those of SEHHoldSupport.
  bool Holds = false;
  X86UnwindingCalls Calls = 0;

  SEHHoldNames &operator|=(const SEHHoldNames &Other) {
    Holds |= Other.Holds;
    Calls |= Other.Calls;
    return *this;
  }
};

/// Declare those of \p Names that are not among the \p Declared, and add them
/// to these.
template <typename Stream>
void declareSEHHoldNames(Stream &OS, const SEHHoldNames &Names,
                         SEHHoldNames &Declared) {
  if (Names.Holds && !Declared.Holds)
    OS << SEHHoldSupport;
  if (const X86UnwindingCalls Calls = Names.Calls & ~Declared.Calls)
    OS << x86UnwindingCalls(Calls);
  Declared |= Names;
}

/// Whether \p Name, which is called, is a function that stays a call in a
/// `__try`. A name of the compiler's or of the writers' own may be a macro,
/// or a function that is always expanded, unless it is among the \p Routines
/// that the definition calls.
bool isKeptRoutine(llvm::StringRef Name, const llvm::StringSet<> *Routines);

/// The tokens Clang reads of a printed definition: no comment, and of what
/// is printed for Clang and for another compiler only the first. Where a
/// condition is another one the tokens of both branches follow each other.
class PrintedDefinition {
public:
  /// None where \p Text holds something that is no C token.
  static std::optional<PrintedDefinition> read(llvm::StringRef Text);

  /// They end with an End token. Offsets are those in the text read.
  llvm::ArrayRef<csyntax::Token> tokens() const { return Tokens; }
  /// The place of the first token of the definition with a `__try` that
  /// begins at the byte \p From or behind it, and none where there is none.
  /// Others may stand before it: a CRT's start-up code begins with an entry
  /// that hands on a register.
  std::optional<size_t> guarded(size_t From) const;

  PrintedDefinition(PrintedDefinition &&) = default;
  PrintedDefinition &operator=(PrintedDefinition &&) = default;

private:
  PrintedDefinition() = default;

  /// The text the tokens point into, with a blank for each byte of the marks
  /// of a source recorder.
  std::unique_ptr<std::string> Blanked;
  std::vector<csyntax::Token> Tokens;
};

/// Text to put into a printed definition.
struct TextInsertion {
  /// The byte it goes before.
  size_t At = 0;
  std::string Text;
};

/// What makes the `__try`s of a definition right for Clang, by its place.
struct SEHEdges {
  std::vector<TextInsertion> Insertions;
  X86UnwindingCalls Calls = 0;
};

/// The edges the holds in \p Definition need. None where its statements
/// cannot be told for certain. \p Printed is what was read of it, and
/// \p Routines, if known, the names of the routines it calls. With
/// \p NumberedFrom, where the definition itself begins, also those that keep
/// the number of the `__try` right on 32-bit x86, and what makes a call of an
/// intrinsic.
std::optional<SEHEdges>
placeSEHEdges(llvm::StringRef Definition, const PrintedDefinition &Printed,
              const llvm::StringSet<> *Routines = nullptr,
              std::optional<size_t> NumberedFrom = std::nullopt);

/// What a definition is finished by.
struct HeldDefinition {
  /// The byte the words it begins with go before.
  size_t WordsAt = 0;
  FaultCare Care = FaultCare::Held;
  /// Whether each `__try` whose handler needs values kept begins with a hold.
  bool Complete = true;
  /// Whether Clang keeps a number of the `__try` the code is in.
  bool Numbered = false;
  /// The names of the routines it calls.
  const llvm::StringSet<> *Routines = nullptr;
};

struct FinishedDefinition {
  /// What went in, by the places before.
  std::vector<TextInsertion> Insertions;
  SEHHoldNames Names;
};

/// Finish the definition \p Text: put in the edges it needs and the words it
/// begins with. Where the edges have no certain place, or a hold is missing,
/// the words leave it unoptimized. One that prints no `__try` stays as it is.
/// \p General tells of its tokens whether it computes with general registers
/// alone.
FinishedDefinition finishHeldDefinition(
    std::string &Text, const HeldDefinition &Held,
    llvm::function_ref<bool(llvm::ArrayRef<csyntax::Token>)> General);

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_COFFSEHHOLDS_H

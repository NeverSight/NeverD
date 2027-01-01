//===- UnalignedMemory.h - Scalar source memory spelling --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_UNALIGNEDMEMORY_H
#define NEVERD_BACKEND_C_UNALIGNEDMEMORY_H

#include "neverd/ArchSupport.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_memory {

using ScalarPointerSpelling = CEmitterOptions::ScalarPointerSpelling;

/// An unmapped literal zero used as a machine address. A C null constant
/// lets compilers discard the access or even replace the stored value.
/// Read one volatile array element for the address. GCC can still fold a
/// scalar compound literal when a copy stages its address in a temporary.
/// The target's access width, ordering and value stay unchanged.
inline constexpr llvm::StringLiteral ZeroAddress =
    "(*(volatile uintptr_t[]){0})";

/// Whether the C of \p A and \p Format moves eight bytes as a pair of
/// registers, and takes a pointer to them for a multiple of eight.
inline bool movesAlignedPairs(Arch A, BinaryFormat Format) {
  // The i386 System V ABI and Apple's 32-bit ARM align them to four.
  if (A == Arch::X86)
    return Format == BinaryFormat::COFF;
  if (A == Arch::ARM && Format == BinaryFormat::MachO)
    return false;
  return getTargetRegInfo(A).integerReturnWordBytes() == 4;
}

/// Spells scalar accesses so that they promise no alignment the target's
/// compilers would act on.
inline void applyTargetAlignment(CEmitterOptions &Opts,
                                 const BinaryImage *Image) {
  // MSA LD/ST allow any byte address even when scalar LH/LW/LD would fault.
  // A standalone MIPS unit has no image profile ruling those accesses out.
  const auto Target = Image ? Image->Arch : Opts.TheArch;
  if (isMIPS(Target) && (!Image || (Image->MIPS && Image->MIPS->HasMSA)))
    Opts.ScalarPointers = ScalarPointerSpelling::AliasTypes;
  else if (Opts.ScalarPointers == ScalarPointerSpelling::StandardTypes &&
           movesAlignedPairs(Target, Image ? Image->Format : Opts.Format))
    Opts.ScalarPointers = ScalarPointerSpelling::PairAliasTypes;
}

/// A scalar type an access can name directly (`*(uint64_t *)p`), and the
/// alias that reads or writes it at any address under any GCC/Clang build:
/// one byte aligned and allowed to alias every object.  The alias names follow
/// the sizes a classic decompiler prints (`*(_QWORD *)p`); signed integers add
/// `S`.  They are not the identically named types of such a decompiler's
/// headers, which carry neither attribute.
struct Scalar {
  const char *Type;
  const char *Alias;
  /// The type in the names of the memory helpers: `neverd_mem_load_..._i16`.
  const char *Suffix;
  unsigned Bytes;
  bool Integer;
};

inline constexpr Scalar Scalars[] = {
    {"uint8_t", "_BYTE", "u8", 1, true},
    {"int8_t", "_SBYTE", "i8", 1, true},
    {"uint16_t", "_WORD", "u16", 2, true},
    {"int16_t", "_SWORD", "i16", 2, true},
    {"uint32_t", "_DWORD", "u32", 4, true},
    {"int32_t", "_SDWORD", "i32", 4, true},
    {"uint64_t", "_QWORD", "u64", 8, true},
    {"int64_t", "_SQWORD", "i64", 8, true},
    {"unsigned __int128", "_OWORD", "u128", 16, true},
    {"__int128", "_SOWORD", "i128", 16, true},
    {"float", "_FLOAT", "f32", 4, false},
    {"double", "_DOUBLE", "f64", 8, false},
};

/// Whether C that reads or writes \p Bytes through a plain pointer assumes the
/// address aligned: compilers move a 16-byte object with aligned vector
/// instructions, also a volatile one.
inline constexpr bool assumesAlignment(uint64_t Bytes) { return Bytes >= 16; }

/// MC68020 CAS.W and CAS.L can operate even at an odd address.
inline bool byteAlignedCompareExchange(Arch Target, unsigned Bytes) {
  return Target == Arch::M68K &&
         (Bytes == sizeof(uint16_t) || Bytes == sizeof(uint32_t));
}

/// Give the builtin a pointer to a type aligned to one byte. Keep the local
/// typedef inside typeof so it cannot shadow a name in Address.
inline std::string byteAlignedAtomicPointer(llvm::StringRef Type,
                                            llvm::StringRef Address,
                                            bool Volatile = false) {
  return "(__typeof__(({ typedef " + Type.str() +
         " neverd_atomic_value __attribute__((aligned(1), may_alias)); (" +
         (Volatile ? "volatile " : "") +
         "neverd_atomic_value *)0; })))(uintptr_t)(" + Address.str() + ")";
}

/// The object of \p Type at \p Address, a pointer operand's text, as one
/// access with \p Qualifiers that claims no alignment.
inline std::string packedObject(llvm::StringRef Type,
                                llvm::StringRef Qualifiers,
                                llvm::StringRef Address) {
  return ("((" + Qualifiers + " struct __attribute__((packed, may_alias)) { " +
          Type + " value; } *)" + Address + ")->value")
      .str();
}

/// Whether an access to \p S names its alias in \p Spelling.
inline constexpr bool namesAlias(const Scalar &S,
                                 ScalarPointerSpelling Spelling) {
  return Spelling == ScalarPointerSpelling::AliasTypes ||
         (Spelling == ScalarPointerSpelling::PairAliasTypes && S.Bytes == 8);
}

/// The type an access to \p Type names in \p Spelling, or empty if such an
/// access is a byte copy instead.
inline std::string alias(llvm::StringRef Type, ScalarPointerSpelling Spelling) {
  for (const auto &S : Scalars) {
    if (Type != S.Type)
      continue;
    if (namesAlias(S, Spelling))
      return S.Alias;
    return assumesAlignment(S.Bytes) ? std::string() : S.Type;
  }
  return {};
}

/// The scalars that a unit's accesses name, which writeTypes declares.
class AccessedScalars {
public:
  /// Notes an access to \p Type in \p Spelling.
  void note(llvm::StringRef Type, ScalarPointerSpelling Spelling) {
    const std::string Name = alias(Type, Spelling);
    Any |= !Name.empty();
    Aliases |= !Name.empty() && Name != Type;
  }
  bool any() const { return Any; }
  bool aliases() const { return Aliases; }

private:
  bool Any = false;
  bool Aliases = false;
};

/// \p Type's short name in helper names, or empty if it is no scalar here.
inline std::string suffix(llvm::StringRef Type) {
  for (const auto &S : Scalars)
    if (Type == S.Type)
      return S.Suffix;
  return {};
}

/// Whether \p Text is an integer access in either spelling, parenthesized or
/// not: `*(uint64_t *)p`, `*(_QWORD *)p`.
inline bool integerAccess(llvm::StringRef Text) {
  if (!Text.consume_front("(*("))
    Text.consume_front("*(");
  const auto Names = [&](llvm::StringRef Name) {
    return Text.starts_with(Name) &&
           Text.drop_front(Name.size()).starts_with(" *)");
  };
  return llvm::any_of(Scalars, [&](const Scalar &S) {
    return S.Integer && (Names(S.Alias) || Names(S.Type));
  });
}

/// What the accesses to \p Accessed in \p Spelling need before the code that
/// uses them: the alias types, and a note of what the standard types assume.
template <typename Stream>
inline void writeTypes(Stream &OS, ScalarPointerSpelling Spelling,
                       const AccessedScalars &Accessed) {
  if (Spelling != ScalarPointerSpelling::AliasTypes) {
    OS << "/* Scalars are read and written through plain pointer casts at any "
          "address:\n   build for a target with unaligned access, with "
          "-fno-strict-aliasing. */\n\n";
    if (!Accessed.aliases())
      return;
    OS << "/* Eight bytes that need not be aligned: this target moves them in "
          "halves. */\n"
          "#if defined(__clang__) || defined(__GNUC__)\n"
          "#define NEVERD_ANY_ADDRESS __attribute__((aligned(1), may_alias))\n"
          "#else\n"
          "#define NEVERD_ANY_ADDRESS\n"
          "#endif\n";
    for (const auto &S : Scalars)
      if (namesAlias(S, Spelling))
        OS << "typedef " << S.Type << " " << S.Alias
           << " NEVERD_ANY_ADDRESS;\n";
    OS << "#undef NEVERD_ANY_ADDRESS\n\n";
    return;
  }
  OS << "#ifndef NEVERD_UNALIGNED_SCALARS\n"
        "#define NEVERD_UNALIGNED_SCALARS\n"
        "#if !defined(__clang__) && !defined(__GNUC__)\n"
        "#error \"unaligned pointer output requires Clang or GCC\"\n"
        "#endif\n";
  for (const auto &S : Scalars) {
    // 32-bit targets have no __int128; an access of that width could not be
    // spelled in either form there.
    const bool Wide = S.Bytes == 16;
    if (Wide)
      OS << "#if defined(__SIZEOF_INT128__)\n";
    OS << "typedef " << S.Type << " " << S.Alias
       << " __attribute__((aligned(1), may_alias));\n"
       << "_Static_assert(sizeof(" << S.Alias << ") == " << S.Bytes
       << " && _Alignof(" << S.Alias
       << ") == 1, \"unaligned scalar layout\");\n";
    if (Wide)
      OS << "#endif\n";
  }
  OS << "#endif\n\n";
}

/// Whether \p Text is one string literal: `"text"`, `L"text"`.
inline bool singleStringLiteral(llvm::StringRef Text) {
  if (!Text.consume_front("u8") && !Text.consume_front("L") &&
      !Text.consume_front("u"))
    Text.consume_front("U");
  if (Text.size() < 2 || Text.front() != '"' || Text.back() != '"')
    return false;
  for (size_t I = 1; I + 1 < Text.size(); ++I)
    if (Text[I] == '"' || (Text[I] == '\\' && ++I + 1 == Text.size()))
      return false;
  return true;
}

/// Whether \p Text is the address of a string literal's bytes, which needs no
/// conversion to a data pointer: `"text"`, `("text" + 7)`.
inline bool stringLiteralAddress(llvm::StringRef Text) {
  if (singleStringLiteral(Text))
    return true;
  if (!Text.consume_front("(") || !Text.consume_back(")"))
    return false;
  const size_t Plus = Text.rfind(" + ");
  return Plus != llvm::StringRef::npos &&
         singleStringLiteral(Text.take_front(Plus)) &&
         !Text.drop_front(Plus + 3).empty() &&
         llvm::all_of(Text.drop_front(Plus + 3),
                      [](char C) { return llvm::isDigit(C); });
}

/// \p Text as the operand of a cast.  A name, a number, a string literal or
/// one balanced parenthesized whole binds as tightly as the cast already;
/// anything else, an embedded assignment included, is parenthesized.
inline std::string castOperand(llvm::StringRef Text) {
  if (!Text.empty() &&
      llvm::all_of(Text, [](char C) { return llvm::isAlnum(C) || C == '_'; }))
    return Text.str();
  if (singleStringLiteral(Text))
    return Text.str();
  bool Whole = Text.size() >= 2 && Text.front() == '(' && Text.back() == ')';
  int Depth = 0;
  char Quote = 0;
  for (size_t I = 0; Whole && I < Text.size(); ++I) {
    const char C = Text[I];
    if (Quote) {
      if (C == '\\')
        ++I;
      else if (C == Quote)
        Quote = 0;
    } else if (C == '"' || C == '\'') {
      Quote = C;
    } else if (C == '(') {
      ++Depth;
    } else if (C == ')' && --Depth == 0 && I + 1 != Text.size()) {
      Whole = false;
    }
  }
  if (Whole && Depth == 0 && !Quote)
    return Text.str();
  return "(" + Text.str() + ")";
}

/// The access to \p Alias at \p Address, a unary expression:
/// `*(_QWORD *)p`.  An operand of a postfix operator parenthesizes it.
inline std::string access(llvm::StringRef Alias, llvm::StringRef Address,
                          bool AbsoluteZero = false) {
  // A real machine access at address zero can read memory or fault. A plain
  // null dereference instead lets the C compiler delete the entire path.
  const std::string Pointer =
      "(" + Alias.str() + (AbsoluteZero ? " volatile *)" : " *)");
  // A machine address is a pointer-width integer or an object pointer, and
  // C converts either to the access pointer directly.  An address-of may
  // designate a function, whose pointer converts only through an integer.
  if (Address.starts_with("&"))
    return "*" + Pointer + "(uintptr_t)(" + Address.str() + ")";
  return "*" + Pointer + castOperand(Address);
}

/// \p Text without the parentheses that enclose all of it, when there are
/// such parentheses.
inline std::string unparenthesized(llvm::StringRef Text) {
  if (Text.size() < 2 || Text.front() != '(' || Text.back() != ')')
    return Text.str();
  int Depth = 0;
  char Quote = 0;
  for (size_t I = 0; I < Text.size(); ++I) {
    const char C = Text[I];
    if (Quote) {
      if (C == '\\')
        ++I;
      else if (C == Quote)
        Quote = 0;
    } else if (C == '"' || C == '\'') {
      Quote = C;
    } else if (C == '(') {
      ++Depth;
    } else if (C == ')' && --Depth == 0 && I + 1 != Text.size()) {
      return Text.str();
    }
  }
  return Depth == 0 && !Quote ? Text.drop_front().drop_back().str()
                              : Text.str();
}

/// Whether \p Text is one conversion of an address to an integer, which a
/// cast applies to as it is: `(uintptr_t)p`, `(uintptr_t)&frame.var_m50`,
/// `(uintptr_t)((uint8_t *)&frame.var_m50 + 8)`.
inline bool integerConversion(llvm::StringRef Text) {
  if (!Text.consume_front("(uintptr_t)") || Text.empty())
    return false;
  if (Text.front() == '(')
    return castOperand(Text) == Text;
  Text.consume_front("&");
  return !Text.empty() &&
         (llvm::isAlpha(Text.front()) || Text.front() == '_') &&
         llvm::all_of(Text, [](char C) {
           return llvm::isAlnum(C) || C == '_' || C == '.' || C == '[' ||
                  C == ']';
         });
}

/// \p Address as the integer operand of a pointer cast.
inline std::string integerOperand(llvm::StringRef Address) {
  if (integerConversion(Address))
    return Address.str();
  return "(uintptr_t)(" + Address.str() + ")";
}

// The caller supplies a fresh, exact-type value carrier. In particular, a
// source local whose address escapes cannot be the destination of a load:
// memcpy forbids overlapping source and destination objects.
inline std::string loadCopy(llvm::StringRef Value, llvm::StringRef Address,
                            llvm::StringRef Size) {
  if (const std::string Bytes = unparenthesized(Address);
      stringLiteralAddress(Bytes) || stringLiteralAddress(Address))
    return "__builtin_memcpy(&" + Value.str() + ", " +
           (singleStringLiteral(Bytes) ? Bytes : Address.str()) + ", " +
           Size.str() + ")";
  return "__builtin_memcpy(&" + Value.str() + ", (const void *)" +
         integerOperand(Address) + ", " + Size.str() + ")";
}

inline std::string storeCopy(llvm::StringRef Address, llvm::StringRef Value,
                             llvm::StringRef Size) {
  return "__builtin_memcpy((void *)" + integerOperand(Address) + ", &" +
         Value.str() + ", " + Size.str() + ")";
}

/// A byte count, or the byte a fill stores, as the C writers print numbers.
inline std::string byteNumber(uint64_t Value) {
  return Value < 10 ? std::to_string(Value) : "0x" + llvm::utohexstr(Value);
}

/// The byte each of \p Value's \p Bytes low bytes is, where they are all
/// alike: the byte memset stores for a fill of elements of \p Value.
inline std::optional<uint8_t> uniformByte(uint64_t Value, unsigned Bytes) {
  const auto Byte = static_cast<uint8_t>(Value);
  for (unsigned I = 1; I < Bytes && I < 8; ++I)
    if (static_cast<uint8_t>(Value >> (8 * I)) != Byte)
      return std::nullopt;
  return Byte;
}

/// The bytes \p Count elements of \p Element bytes take; none where a
/// string instruction would fault first, past 2^63 bytes.
inline std::optional<uint64_t> elementBytes(uint64_t Count, unsigned Element) {
  if (!Element || Count > (uint64_t{1} << 63) / Element)
    return std::nullopt;
  return Count * Element;
}

/// A forward fill (REP STOS) or copy (REP MOVS) of flat memory as the C
/// library's, which writes exactly the instruction's bytes where its caller
/// proved it does: a fill whose value's bytes are alike, a copy whose ranges
/// cannot overlap.  The addresses are integers.
inline std::string fillCall(llvm::StringRef Destination, llvm::StringRef Byte,
                            llvm::StringRef Size) {
  return "__builtin_memset((void *)" + integerOperand(Destination) + ", " +
         Byte.str() + ", " + Size.str() + ");\n";
}
inline std::string copyCall(llvm::StringRef Destination, llvm::StringRef Source,
                            llvm::StringRef Size) {
  return "__builtin_memcpy((void *)" + integerOperand(Destination) +
         ", (void *)" + integerOperand(Source) + ", " + Size.str() + ");\n";
}

} // namespace neverd::c_memory

#endif

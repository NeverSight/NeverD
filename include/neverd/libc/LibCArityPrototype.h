//===- LibCArityPrototype.h - Declarations from arity tables ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// C library declarations for calls whose argument count alone does
/// not determine their physical parameter locations.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIBC_LIBCARITYPROTOTYPE_H
#define NEVERD_LIBC_LIBCARITYPROTOTYPE_H

#include "neverd/debug/DebugContext.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCTablePrototype.h"
#include "neverd/libc/LibCVariant.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace neverd::libc {

/// The standard size-based allocation calls. A successful realloc may
/// reuse its input, so none of these promises a particular argument back.
inline bool isStandardAllocation(std::string_view Name) {
  return Name == "malloc" || Name == "calloc" || Name == "realloc";
}

/// A match can point inside the first argument. It need not be the
/// argument itself. The character arguments are int even on LP64.
enum class ByteSearch { Character, BoundedCharacter, String, Memory };

inline std::optional<ByteSearch> byteSearchArguments(std::string_view Name) {
  if (Name == "strchr" || Name == "strrchr" || Name == "strchrnul" ||
      Name == "rawmemchr")
    return ByteSearch::Character;
  if (Name == "memchr" || Name == "memrchr")
    return ByteSearch::BoundedCharacter;
  if (Name == "strstr" || Name == "strcasestr" || Name == "strpbrk")
    return ByteSearch::String;
  if (Name == "memmem")
    return ByteSearch::Memory;
  return std::nullopt;
}

/// Scalar ABI types for GNU imports without a selected header declaration.
/// On GNU ILP32 and LP64 targets, long, size_t, ssize_t and the original
/// off_t follow the pointer width. Large file offsets, long long and
/// intmax_t remain 64 bits on both data models.
inline std::optional<FunctionSym> gnuScalarPrototype(std::string_view Name,
                                                     LibCVariant Variant,
                                                     uint16_t PointerBytes) {
  if (Variant != LibCVariant::GNU ||
      (PointerBytes != sizeof(uint32_t) && PointerBytes != sizeof(uint64_t)))
    return std::nullopt;
  const auto Integer = [] { return NdType::makeInt(sizeof(int32_t)); };
  const auto Size = [PointerBytes] {
    return NdType::makeInt(PointerBytes, /*Signed=*/false);
  };
  const auto Pointer = [PointerBytes] {
    auto Type = NdType::makePtr();
    Type->Size = PointerBytes;
    return Type;
  };
  FunctionSym Function;
  if (Name == "lseek" || Name == "lseek64") {
    const auto Bytes = Name == "lseek64" ? sizeof(int64_t) : PointerBytes;
    Function.ReturnType = NdType::makeInt(Bytes);
    Function.Params.emplace_back("fd", Integer());
    Function.Params.emplace_back("offset", NdType::makeInt(Bytes));
    Function.Params.emplace_back("whence", Integer());
  } else if (Name == "strcmp" || Name == "strcasecmp" || Name == "strncmp" ||
             Name == "strncasecmp" || Name == "memcmp") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("s1", Pointer());
    Function.Params.emplace_back("s2", Pointer());
    if (Name != "strcmp" && Name != "strcasecmp")
      Function.Params.emplace_back("n", Size());
  } else if (auto Search = byteSearchArguments(Name)) {
    Function.ReturnType = Pointer();
    Function.Params.emplace_back("s", Pointer());
    switch (*Search) {
    case ByteSearch::Character:
    case ByteSearch::BoundedCharacter:
      Function.Params.emplace_back("c", Integer());
      if (*Search == ByteSearch::BoundedCharacter)
        Function.Params.emplace_back("n", Size());
      break;
    case ByteSearch::String:
      Function.Params.emplace_back("s2", Pointer());
      break;
    case ByteSearch::Memory:
      Function.Params.emplace_back("n", Size());
      Function.Params.emplace_back("needle", Pointer());
      Function.Params.emplace_back("needlelen", Size());
      break;
    }
  } else if (Name == "strcpy" || Name == "strncpy" || Name == "strcat" ||
             Name == "strncat" || Name == "memcpy" || Name == "memmove" ||
             Name == "memset") {
    Function.ReturnType = Pointer();
    Function.ReturnedParameter = 0;
    Function.Params.emplace_back("dest", Pointer());
    if (Name == "memset")
      Function.Params.emplace_back("c", Integer());
    else
      Function.Params.emplace_back("src", Pointer());
    if (Name != "strcpy" && Name != "strcat")
      Function.Params.emplace_back("n", Size());
  } else if (libintlFormatArguments(Name)) {
    const auto Lookup = Name.starts_with("__") ? Name.substr(2) : Name;
    Function.ReturnType = Pointer();
    if (Lookup.starts_with('d'))
      Function.Params.emplace_back("domainname", Pointer());
    if (Lookup.ends_with("ngettext")) {
      Function.Params.emplace_back("msgid1", Pointer());
      Function.Params.emplace_back("msgid2", Pointer());
      Function.Params.emplace_back("n", Size());
    } else {
      Function.Params.emplace_back("msgid", Pointer());
    }
    if (Lookup.starts_with("dc"))
      Function.Params.emplace_back("category", Integer());
  } else if (Name == "strlen" || Name == "strnlen" || Name == "mblen" ||
             Name == "mbrlen") {
    Function.ReturnType = Name == "mblen" ? Integer() : Size();
    Function.Params.emplace_back("s", Pointer());
    if (Name != "strlen")
      Function.Params.emplace_back("n", Size());
    if (Name == "mbrlen")
      Function.Params.emplace_back("ps", Pointer());
  } else if (Name == "mbsinit") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("ps", Pointer());
  } else if (Name == "mbtowc" || Name == "mbrtowc" || Name == "mbstowcs" ||
             Name == "wcstombs" || Name == "mbsrtowcs" || Name == "wcsrtombs") {
    Function.ReturnType = Name == "mbtowc" ? Integer() : Size();
    Function.Params.emplace_back("dest", Pointer());
    const bool RestartableString = Name == "mbsrtowcs" || Name == "wcsrtombs";
    auto Source = Pointer();
    if (RestartableString)
      Source->Pointee = Pointer();
    Function.Params.emplace_back("src", std::move(Source));
    Function.Params.emplace_back("n", Size());
    if (RestartableString || Name == "mbrtowc")
      Function.Params.emplace_back("ps", Pointer());
  } else if (Name == "strtol" || Name == "strtoul" || Name == "strtoll" ||
             Name == "strtoull" || Name == "strtoimax" || Name == "strtoumax") {
    const auto Bytes =
        Name == "strtol" || Name == "strtoul" ? PointerBytes : sizeof(int64_t);
    Function.ReturnType = NdType::makeInt(Bytes, !Name.starts_with("strtou"));
    Function.Params.emplace_back("nptr", Pointer());
    auto End = Pointer();
    End->Pointee = Pointer();
    Function.Params.emplace_back("endptr", std::move(End));
    Function.Params.emplace_back("base", Integer());
  } else if (Name == "read" || Name == "write") {
    Function.ReturnType = NdType::makeInt(PointerBytes);
    Function.Params.emplace_back("fd", Integer());
    Function.Params.emplace_back("buf", Pointer());
    Function.Params.emplace_back("count", Size());
  } else if (Name == "sysconf") {
    Function.ReturnType = NdType::makeInt(PointerBytes);
    Function.Params.emplace_back("name", Integer());
  } else if (Name == "isatty" || Name == "close" || Name == "dup" ||
             Name == "dup2") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("fd", Integer());
    if (Name == "dup2")
      Function.Params.emplace_back("newfd", Integer());
  } else if (Name == "__ctype_get_mb_cur_max") {
    Function.ReturnType = Size();
  } else if (Name == "fread" || Name == "fwrite") {
    // Counts are in elements. Both factors and the result are size_t.
    Function.ReturnType = Size();
    Function.Params.emplace_back("ptr", Pointer());
    Function.Params.emplace_back("size", Size());
    Function.Params.emplace_back("count", Size());
    Function.Params.emplace_back("stream", Pointer());
  } else if (Name == "ftell" || Name == "fseek") {
    auto Offset = NdType::makeInt(PointerBytes);
    Function.ReturnType = Name == "ftell" ? Offset : Integer();
    Function.Params.emplace_back("stream", Pointer());
    if (Name == "fseek") {
      Function.Params.emplace_back("offset", std::move(Offset));
      Function.Params.emplace_back("whence", Integer());
    }
  } else if (Name == "fileno" || Name == "fflush" || Name == "fclose" ||
             Name == "feof" || Name == "ferror" || Name == "fgetc" ||
             Name == "getc" || Name == "clearerr" || Name == "rewind") {
    Function.ReturnType =
        Name == "clearerr" || Name == "rewind" ? NdType::makeVoid() : Integer();
    Function.Params.emplace_back("stream", Pointer());
  } else if (Name == "putc" || Name == "fputc") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("c", Integer());
    Function.Params.emplace_back("stream", Pointer());
  } else if (Name == "puts" || Name == "fputs") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("s", Pointer());
    if (Name == "fputs")
      Function.Params.emplace_back("stream", Pointer());
  } else if (isStandardAllocation(Name)) {
    Function.ReturnType = Pointer();
    if (Name == "calloc")
      Function.Params.emplace_back("count", Size());
    if (Name == "realloc")
      Function.Params.emplace_back("ptr", Pointer());
    Function.Params.emplace_back("size", Size());
  } else if (Name == "free") {
    Function.ReturnType = NdType::makeVoid();
    Function.Params.emplace_back("ptr", Pointer());
  } else if (Name == "sigemptyset" || Name == "sigfillset" ||
             Name == "sigpending" || Name == "sigsuspend" ||
             Name == "sigaddset" || Name == "sigdelset" ||
             Name == "sigismember") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("set", Pointer());
    if (Name == "sigaddset" || Name == "sigdelset" || Name == "sigismember")
      Function.Params.emplace_back("signum", Integer());
  } else if (Name == "sigprocmask" || Name == "pthread_sigmask" ||
             Name == "sigaction") {
    Function.ReturnType = Integer();
    const bool Action = Name == "sigaction";
    Function.Params.emplace_back(Action ? "signum" : "how", Integer());
    Function.Params.emplace_back(Action ? "act" : "set", Pointer());
    Function.Params.emplace_back(Action ? "oldact" : "oldset", Pointer());
  } else if (Name == "sigwait" || Name == "sigwaitinfo" ||
             Name == "sigtimedwait") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("set", Pointer());
    Function.Params.emplace_back(Name == "sigwait" ? "sig" : "info", Pointer());
    if (Name == "sigtimedwait")
      Function.Params.emplace_back("timeout", Pointer());
  } else if (Name == "sigaltstack") {
    Function.ReturnType = Integer();
    Function.Params.emplace_back("ss", Pointer());
    Function.Params.emplace_back("old_ss", Pointer());
  } else if (Name == "kill" || Name == "killpg" || Name == "raise" ||
             Name == "siginterrupt") {
    Function.ReturnType = Integer();
    if (Name == "kill" || Name == "killpg")
      Function.Params.emplace_back(Name == "kill" ? "pid" : "pgrp", Integer());
    Function.Params.emplace_back("sig", Integer());
    if (Name == "siginterrupt")
      Function.Params.emplace_back("interrupt", Integer());
  } else if (Name == "getpid" || Name == "getppid" || Name == "getpgrp") {
    Function.ReturnType = Integer();
  } else {
    return std::nullopt;
  }
  Function.Name = std::string(Name);
  Function.CallConv = DebugCallConv::Cdecl;
  Function.PrototypeFromCLibrary = true;
  return Function;
}

/// These GNU accessors return the address of library-owned storage.
/// For the ctype accessors that storage contains a table pointer.
inline bool isGNUThreadStorageAccessor(std::string_view Name) {
  return Name == "__errno_location" || Name == "__ctype_b_loc" ||
         Name == "__ctype_tolower_loc" || Name == "__ctype_toupper_loc";
}

/// The scalar declarations shared by physical call binding and readers of
/// imported results. Reuse the startup table for its accessor signatures.
inline std::optional<FunctionSym>
gnuImportPrototype(std::string_view Name, LibCVariant Variant, Arch Target) {
  if (Variant != LibCVariant::GNU)
    return std::nullopt;
  if (isGNUThreadStorageAccessor(Name))
    return tablePrototype(Name, BinaryFormat::ELF, Target);
  // GNU MIPS passes wchar_t as int and wint_t as unsigned int in all
  // three ABIs. Their signedness cannot be inferred from pointer width.
  if (isMIPS(Target) && (Name == "wctomb" || Name == "wcrtomb" ||
                         Name == "btowc" || Name == "wctob")) {
    const auto Type = [Target](std::string_view Spelling) {
      return tableType(Spelling, BinaryFormat::ELF, Target);
    };
    FunctionSym Function;
    Function.Name = std::string(Name);
    Function.CallConv = DebugCallConv::Cdecl;
    Function.PrototypeFromCLibrary = true;
    if (Name == "btowc" || Name == "wctob") {
      Function.ReturnType = Type(Name == "btowc" ? "unsigned int" : "int");
      Function.Params.emplace_back(
          "c", Type(Name == "btowc" ? "int" : "unsigned int"));
    } else {
      Function.ReturnType = Type(Name == "wcrtomb" ? "size_t" : "int");
      Function.Params.emplace_back("s", Type("char *"));
      Function.Params.emplace_back("wc", Type("int"));
      if (Name == "wcrtomb")
        Function.Params.emplace_back("ps", Type("mbstate_t *"));
    }
    return Function;
  }
  return gnuScalarPrototype(Name, Variant,
                            getTargetRegInfo(Target).PointerSize);
}

/// The declaration of the C library routine \p Name of \p Variant that takes
/// floating arguments, as its arity table counts them (libcArity), for an
/// image of \p PointerBytes pointers whose platform headers declare it
/// nowhere NeverD reads: an MSVC image's UCRT math names `log` and `exp` by
/// its import table alone.  The tables list such a routine by its floating
/// return (floatReturnBytes), of its arguments' width, or name the other
/// result it has (LibCMathResult).  The integers and pointers after its
/// floating arguments are words where an int, a long and a pointer are one
/// alike; elsewhere no count tells their types.  A routine they give no row, or
/// one of arguments in no order they tell, has none.
inline std::optional<FunctionSym> arityFloatPrototype(std::string_view Name,
                                                      LibCVariant Variant,
                                                      uint16_t PointerBytes) {
  const std::optional<LibCArity> Arity =
      libcArityForSymbol(Name, Variant, PointerBytes);
  constexpr uint16_t IntBytes = 4;
  if (!Arity || Arity->FpArgs <= 0 || Arity->IntArgs < 0 ||
      (Arity->IntArgs && (!Arity->FpFirst || PointerBytes != IntBytes)))
    return std::nullopt;
  FunctionSym Function;
  switch (Arity->Result) {
  case LibCMathResult::ByArguments:
    if (const uint16_t Bytes = floatReturnBytes(*Arity))
      Function.ReturnType = NdType::makeFloat(Bytes);
    else
      return std::nullopt;
    break;
  case LibCMathResult::Int:
    Function.ReturnType = NdType::makeInt(IntBytes, /*Signed=*/true);
    break;
  case LibCMathResult::Long:
    Function.ReturnType = NdType::makeInt(
        Variant == LibCVariant::Windows ? IntBytes : PointerBytes,
        /*Signed=*/true);
    break;
  case LibCMathResult::LongLong:
    Function.ReturnType = NdType::makeInt(sizeof(int64_t), /*Signed=*/true);
    break;
  case LibCMathResult::Pointer:
    Function.ReturnType = NdType::makePtr();
    Function.ReturnType->Size = PointerBytes;
    break;
  case LibCMathResult::Void:
    Function.ReturnType = NdType::makeVoid();
    break;
  }
  Function.Name = std::string(Name);
  Function.CallConv = DebugCallConv::Cdecl;
  Function.PrototypeFromCLibrary = true;
  const uint16_t FloatBytes = Arity->FpIsFloat ? sizeof(float) : sizeof(double);
  for (int I = 0; I < Arity->FpArgs; ++I)
    Function.Params.emplace_back(std::string(), NdType::makeFloat(FloatBytes));
  for (int I = 0; I < Arity->IntArgs; ++I)
    Function.Params.emplace_back(std::string(),
                                 NdType::makeInt(IntBytes, /*Signed=*/true));
  return Function;
}

} // namespace neverd::libc

#endif // NEVERD_LIBC_LIBCARITYPROTOTYPE_H

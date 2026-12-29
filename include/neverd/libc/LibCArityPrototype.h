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
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace neverd::libc {

/// The large-file seek offset occupies two words on a 32-bit ABI.
/// Keep its type until the target assigns the argument and return registers.
inline std::optional<FunctionSym> largeFileSeekPrototype(std::string_view Name,
                                                         LibCVariant Variant) {
  if (Variant != LibCVariant::GNU || Name != "lseek64")
    return std::nullopt;
  FunctionSym Function;
  Function.Name = std::string(Name);
  Function.CallConv = DebugCallConv::Cdecl;
  Function.PrototypeFromCLibrary = true;
  Function.ReturnType = NdType::makeInt(sizeof(int64_t), /*Signed=*/true);
  for (auto Bytes : {sizeof(int32_t), sizeof(int64_t), sizeof(int32_t)})
    Function.Params.emplace_back(std::string(),
                                 NdType::makeInt(Bytes, /*Signed=*/true));
  return Function;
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

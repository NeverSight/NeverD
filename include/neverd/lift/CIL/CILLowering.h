//===- CILLowering.h - CIL methods as carrier LowIR -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Lower a method's CIL to LowIR on the AArch64 carrier, as the WebAssembly
/// lowering does: its signature is an explicit source ABI, its arguments,
/// locals and evaluation stack slots are function-wide temporaries, and
/// each instruction becomes the operations ECMA-335 partition III gives it.
/// What CIL leaves unspecified the lowering fixes one way, as a runtime may:
/// a shift by the operand's width or more shifts by the count masked to it,
/// and a floating value converted out of an integer's range saturates. What
/// CIL raises an exception for (a division by zero, an overflowed checked
/// operation) calls a throw helper that does not return. An instruction the
/// lowering does not read yet fails clearly.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_CIL_CILLOWERING_H
#define NEVERD_LIFT_CIL_CILLOWERING_H

#include "neverd/Common.h"
#include "neverd/ir/SourceTypeHint.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/CIL/CILCode.h"
#include "neverd/loader/CIL/CILMetadata.h"
#include "neverd/loader/CIL/CILSignature.h"

#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::cil {

/// Where the carrier puts what an assembly's code names.
struct CILLayout {
  /// MethodDef row R's instruction at IL offset O at (R << MethodShift) +
  /// (O << OffsetShift); the blocks the lowering makes at an instruction
  /// take the addresses after it, and those only branches enter (a throw)
  /// follow the method's last instruction.
  static constexpr unsigned MethodShift = 32, OffsetShift = 12;
  static va_t methodAddress(uint32_t Method) {
    return va_t(Method) << MethodShift;
  }
  static va_t codeAddress(uint32_t Method, uint64_t Offset) {
    return methodAddress(Method) + (va_t(Offset) << OffsetShift);
  }
  /// The most IL bytes a method may hold for the addresses to stay apart.
  static constexpr uint64_t MaxCodeBytes = uint64_t(1)
                                           << (MethodShift - OffsetShift - 1);
  /// A method another assembly defines (a MemberRef row) at MemberRefBase
  /// plus 16 times its row; the allocation newobj makes with a constructor
  /// at NewDefBase or NewRefBase plus 16 times the constructor's row; a
  /// static field at FieldBase plus 16 times its row; a user string at
  /// StringBase plus twice its heap index, which keeps its UTF-16 code
  /// units and a terminating zero apart from the next string's; a helper at
  /// HelperBase plus 16 times its number. All lie above every method's
  /// code.
  static constexpr va_t MemberRefBase = va_t(1) << 56;
  static constexpr va_t NewDefBase = (va_t(1) << 56) + (va_t(1) << 52);
  static constexpr va_t NewRefBase = (va_t(1) << 56) + (va_t(1) << 53);
  static constexpr va_t FieldBase = va_t(1) << 57;
  static constexpr va_t StringBase = (va_t(1) << 57) + (va_t(1) << 54);
  static constexpr va_t HelperBase = (va_t(1) << 57) + (va_t(1) << 55);
  static va_t memberRefAddress(uint32_t Row) {
    return MemberRefBase + 16 * va_t(Row);
  }
  static va_t newAddress(uint32_t ConstructorToken) {
    return ((ConstructorToken >> 24) == 0x06 ? NewDefBase : NewRefBase) +
           16 * va_t(ConstructorToken & 0xFFFFFF);
  }
  static va_t fieldAddress(uint32_t Row) { return FieldBase + 16 * va_t(Row); }
  static va_t stringAddress(uint32_t Index) {
    return StringBase + 2 * va_t(Index);
  }
};

/// The helpers the lowering calls: the exceptions CIL's instructions raise,
/// `throw` of an object, and the C library's floating remainders.
enum class CILHelper : uint8_t {
  ThrowDivideByZero,
  ThrowOverflow,
  ThrowNullReference,
  Throw,
  FloatRemainder,
  DoubleRemainder,
};
constexpr unsigned kCILHelperCount = 6;
va_t helperAddress(CILHelper H);
const char *helperName(CILHelper H);
/// Whether the helper returns.
bool helperReturns(CILHelper H);

/// The value kinds of the evaluation stack (III.1.1), as the carrier keeps
/// them: 32- and 64-bit integers, native integers and pointers, the two
/// floating widths, and object references.
enum class StackKind : uint8_t { I4, I8, I, F4, F8, Ref };

/// The kind a value of type \p T takes on the stack, or none for one the
/// lowering does not carry yet (a value type, a generic parameter).
std::optional<StackKind> stackKind(const SigType &T);

/// The source ABI of a method of signature \p Sig on the carrier: `this`
/// first for an instance method, integers and references in x0-x7, floats
/// in v0-v7, the rest on the stack; or an error for a type it cannot carry.
llvm::Expected<SourceFunctionTypeHint> carrierSignature(const Metadata &M,
                                                        const MethodSig &Sig);

/// The bytes a variable of type \p T holds on the carrier: a small integer
/// (bool, char, int8, int16) its own width, a reference 8.
uint16_t variableBytes(const SigType &T);

/// The LowIR of the method \p Code holds.
llvm::Expected<LowFunc> lowerMethod(const Metadata &M, const MethodCode &Code);

} // namespace neverd::cil

#endif // NEVERD_LIFT_CIL_CILLOWERING_H

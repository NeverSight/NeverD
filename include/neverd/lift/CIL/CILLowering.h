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
#include <map>
#include <memory>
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
  /// The dispatch a callvirt makes to a method a derived type may override
  /// at DispatchBase plus 16 times the method's row; the type test isinst or
  /// castclass makes at TypeTestBase plus the type token's table shifted by
  /// 40, 32 times its row, and 16 for a cast.
  static constexpr va_t DispatchBase = (va_t(1) << 56) + (va_t(1) << 54);
  static constexpr va_t TypeTestBase = (va_t(1) << 56) + (va_t(1) << 55);
  /// The allocation newarr makes of an element type at NewArrayBase plus
  /// the type token's table shifted by 40 and 16 times its row. An array is
  /// its length (8 bytes) and then its elements.
  static constexpr va_t NewArrayBase = (va_t(1) << 56) + (va_t(1) << 51);
  static constexpr uint64_t ArrayLengthBytes = 8;
  /// The box of a value type's value at BoxBase plus the type token's table
  /// shifted by 40 and 32 times its row, and its unbox 16 bytes on: the
  /// runtime's object holding a copy of the value at the address it is
  /// given, and the address of the value an object holds.
  static constexpr va_t BoxBase = (va_t(1) << 56) + (va_t(1) << 50);
  static va_t boxAddress(uint32_t TypeToken, bool Unbox) {
    return BoxBase + (va_t(TypeToken >> 24) << 40) +
           32 * va_t(TypeToken & 0xFFFFFF) + (Unbox ? 16 : 0);
  }
  static va_t newArrayAddress(uint32_t TypeToken) {
    return NewArrayBase + (va_t(TypeToken >> 24) << 40) +
           16 * va_t(TypeToken & 0xFFFFFF);
  }
  /// A non-virtual call (`call`) of another assembly's instance method,
  /// which calls that method itself rather than the object's type's
  /// override of it, as a base call does, at NonVirtualBase plus 16 times
  /// its MemberRef row.
  static constexpr va_t NonVirtualBase = (va_t(1) << 56) + (va_t(1) << 49);
  static va_t nonVirtualAddress(uint32_t MemberRef) {
    return NonVirtualBase + 16 * va_t(MemberRef);
  }
  /// A generic method's instance, a MethodSpec row, at MethodSpecBase
  /// plus 16 times its row: a function of its own for each instance.
  static constexpr va_t MethodSpecBase = (va_t(1) << 56) + (va_t(1) << 48);
  static va_t methodSpecAddress(uint32_t Row) {
    return MethodSpecBase + 16 * va_t(Row);
  }
  /// Another assembly's value type's own implementation of the method a
  /// constrained call names (ObjectLayouts::constrainedCall), which takes
  /// the value's address as `this`, at ConstrainedBase plus 16 times its
  /// index among them.
  static constexpr va_t ConstrainedBase = (va_t(1) << 56) + (va_t(1) << 47);
  static va_t constrainedAddress(uint32_t Index) {
    return ConstrainedBase + 16 * va_t(Index);
  }
  static va_t dispatchAddress(uint32_t Method) {
    return DispatchBase + 16 * va_t(Method);
  }
  static va_t typeTestAddress(uint32_t TypeToken, bool Cast) {
    return TypeTestBase + (va_t(TypeToken >> 24) << 40) +
           32 * va_t(TypeToken & 0xFFFFFF) + (Cast ? 16 : 0);
  }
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
  ThrowIndexOutOfRange,
  /// The check stelem makes of a reference stored to an array, which
  /// raises ArrayTypeMismatchException when the array's element type does
  /// not take the object's (III.4.25).
  ArrayStoreCheck,
};
constexpr unsigned kCILHelperCount = 8;
va_t helperAddress(CILHelper H);
const char *helperName(CILHelper H);
/// Whether the helper returns, and whether the C library defines it.
bool helperReturns(CILHelper H);
bool helperFromCLibrary(CILHelper H);

/// The value kinds of the evaluation stack (III.1.1), as the carrier keeps
/// them: 32- and 64-bit integers, native integers and pointers, the two
/// floating widths, object references, and a value type's value, which the
/// carrier keeps in the method's frame and the stack holds the address of.
enum class StackKind : uint8_t { I4, I8, I, F4, F8, Ref, Value };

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

/// The carrier's layout of the objects of a class the assembly defines: its
/// base class's fields first, then its own instance fields in their order,
/// each at the next offset its size divides, and last the fields of a type
/// whose size the C does not know. The C holds an object as this record,
/// which the runtime's allocation (Type__new) gives; nothing else reads the
/// fields where the runtime would keep them.
struct ObjectLayout {
  /// The bytes of the fields the C places, and whether they are the whole
  /// object (no field after them, and no unknown one).
  uint32_t Size = 0;
  uint32_t Align = 1;
  bool Whole = true;
  /// Each placed instance field's offset, by Field row, the base classes'
  /// included.
  std::map<uint32_t, uint32_t> Offsets;
  /// Each instance field the C does not place, and why.
  std::map<uint32_t, std::string> Unplaced;
  /// Why the class has no layout the C knows, or empty.
  std::string Why;
};

/// The carrier's layout of a value type (II.13): its instance fields in
/// their order, each at the next offset its alignment divides, and the
/// whole rounded up to the largest alignment, one byte at least. A generic
/// value type's instance lays out its arguments' types where its fields
/// name its parameters.
struct ValueLayout {
  /// The type as C# names it.
  std::string Name;
  uint32_t Size = 1;
  uint32_t Align = 1;
  struct Field {
    uint32_t Offset = 0;
    /// A field of a built-in type or a reference, as a type no assembly's
    /// tables name (System.Object for any reference).
    SigType Scalar;
    /// A field of a value type: that type's layout.
    const ValueLayout *Value = nullptr;
  };
  /// Each instance field by its name.
  std::map<std::string, Field> Fields;
  /// Why the C has no layout of the type, or empty.
  std::string Why;
};

/// Whether \p T is a value type the layouts read (ValueLayout): a value
/// type or a generic value type's instance, which an enum is not.
bool isValueTypeSignature(const SigType &T);

/// The layouts of an assembly's classes, each computed once, and what its
/// signatures say of other assemblies' types.
class ObjectLayouts {
public:
  explicit ObjectLayouts(const Metadata &M) : M(M) {}
  const ObjectLayout &of(uint32_t TypeDef) const;
  /// The layouts of another assembly \p M's references gave
  /// (Metadata::Referenced), made once.
  const ObjectLayouts &of(const Metadata &Other) const;
  /// The type, the offset and the layout facts of the instance field the
  /// MemberRef \p Row names, of a class of another assembly: the field of
  /// that name and signature its type declares, where the caller gave the
  /// assembly; else why not.
  struct ResolvedField {
    uint32_t Offset = 0;
    std::string Why;
  };
  ResolvedField resolveField(uint32_t Row) const;
  /// Whether the type \p Row names is a value type, as a signature of the
  /// assembly tags it (II.23.2.12: CLASS or VALUETYPE), or none when no
  /// signature does and the assembly does not define it.
  std::optional<bool> isValueType(RowRef Row) const;
  /// The layout of the value type \p T, a type of this assembly's
  /// signatures, computed once.
  const ValueLayout &valueLayout(const SigType &T) const;

  /// What `constrained. Type callvirt Method` calls (III.2.1): for a
  /// reference type, the method on the object the pointer holds; for a
  /// value type that implements the method, that implementation with the
  /// pointer as `this`, this assembly's method or another's stand-in; for
  /// one that does not, the method on the value boxed.
  struct ConstrainedCall {
    enum class Kind { Refused, Reference, Own, Implemented, Boxed };
    Kind How = Kind::Refused;
    /// Own: this assembly's MethodDef row.
    uint32_t Method = 0;
    /// Implemented: the stand-in's address (CILLayout::constrainedAddress).
    va_t Address = 0;
    /// Refused: why.
    std::string Why;
  };
  const ConstrainedCall &constrainedCall(uint32_t TypeToken,
                                         uint32_t MethodToken) const;

private:
  const ObjectLayout &compute(uint32_t TypeDef, unsigned Depth) const;
  /// The layout of value type \p T of assembly \p A, whose generic
  /// parameters \p Arguments stand for (each a layout, or a scalar).
  const ValueLayout &
  valueLayout(const Metadata &A, const SigType &T,
              const std::vector<ValueLayout::Field> &Arguments,
              unsigned Depth) const;
  /// The layouts made, by the name of each type with its arguments; a
  /// layout's address stays as long as the layouts do.
  mutable std::map<std::string, std::unique_ptr<ValueLayout>> Values;
  const Metadata &M;
  mutable std::map<uint32_t, ObjectLayout> Layouts;
  mutable std::optional<std::map<std::pair<uint8_t, uint32_t>, bool>> Tagged;
  mutable std::map<const Metadata *, std::unique_ptr<ObjectLayouts>> Others;
  mutable std::map<std::pair<uint32_t, uint32_t>, ConstrainedCall> Constrained;
  mutable uint32_t ConstrainedStandIns = 0;
};

/// The LowIR of the method \p Code holds. \p Layouts gives the objects'
/// layouts, computed for this method alone when none is given.
llvm::Expected<LowFunc> lowerMethod(const Metadata &M, const MethodCode &Code,
                                    const ObjectLayouts *Layouts = nullptr);

} // namespace neverd::cil

#endif // NEVERD_LIFT_CIL_CILLOWERING_H

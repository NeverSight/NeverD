//===- DebugParamBinding.h - Debug parameters by location -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which parameter of a function's debug signature each recovered parameter
/// holds, matched by where the convention passes each
/// (SourceParameterPlacement), never by position: System V passes
/// `f(double x, int n)` with n in the first integer register.  Without
/// rules or locations, only an integer prefix binds by position, as in
/// every convention.  HighC and LLVM-C share the binding; an MSVC indirect
/// result keeps their own positions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_DEBUGPARAMBINDING_H
#define NEVERD_LIB_BACKEND_C_DEBUGPARAMBINDING_H

#include "neverd/Common.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

class CProjectionIdentifierAllocator;

/// Hold the ordinary identifiers used as type names by this signature before
/// naming its parameters. A parameter can hide a typedef even in the next
/// parameter's declaration.
bool reserveParameterTypeNames(CProjectionIdentifierAllocator &Names,
                               const TypeRef &Type);
bool reserveParameterTypeNames(CProjectionIdentifierAllocator &Names,
                               const FunctionSym &Signature);

/// Where a recovered parameter arrives.
struct RecoveredParamSite {
  /// Its register, or kNoParamReg for a stack argument.
  uint64_t RegOff = kNoParamReg;
  /// Its MedIR parameter index, which numbers a stack argument's slot.
  int MedIndex = -1;
  /// The bytes it holds.
  uint16_t Bytes = 0;
};

/// What a recovered parameter holds of its function's debug signature.
struct DebugParamBinding {
  /// The debug parameter it holds a piece of, or -1.
  int Index = -1;
  /// Where the piece starts in that parameter's value.
  uint16_t Offset = 0;
  /// It holds the whole value the debug type describes.
  bool Whole = false;
  /// It holds the address of a copy of the value, which the convention
  /// passes by reference.
  bool Indirect = false;
  /// It holds the value or the address of a copy of it: the source does not
  /// say which.
  bool Either = false;
  /// It holds the hidden pointer to the result's storage.
  bool Result = false;
  /// The piece's bytes, where the convention's rules placed it; else 0.
  uint16_t Bytes = 0;
};

struct DebugParamBindings {
  /// One per recovered parameter.
  std::vector<DebugParamBinding> Params;
  /// The convention's rules placed the parameters; else at most an integer
  /// prefix bound by position.
  bool Placed = false;
};

/// Where the stack argument \p Index of \p Sites arrives, from the entry
/// stack pointer; none for a register argument or an unknown location.
std::optional<int64_t>
stackParamOffset(Arch A, BinaryFormat F,
                 llvm::ArrayRef<RecoveredParamSite> Sites, size_t Index);

/// Binds \p Signature's parameters to the recovered parameters at \p Sites,
/// completing the signature's types through \p Dbg.  A function of a
/// language with conventions of its own binds none, but Go code built for
/// Go's register ABI, whose parameters placeGoParameters places.
DebugParamBindings
bindDebugParams(Arch A, BinaryFormat F, const FunctionSym &Signature,
                llvm::ArrayRef<RecoveredParamSite> Sites,
                const DebugContext *Dbg,
                InstructionMode EntryMode = InstructionMode::Default);

/// Binds the parameters of a function whose declaration returns a record
/// through MSVC's hidden result pointer where each arrives: under
/// \p Signature with that pointer in its place, after `this` in an instance
/// method and first otherwise, its binding marked Result and the others
/// numbered as \p Signature numbers them.  A register and the home slot it
/// is spilled to bind once, the first.  None unless the convention
/// certainly passes the pointer (an instance method, or a record of other
/// than one, two, four or eight bytes; a free function may return a small
/// one in RAX) and a recovered parameter arrives where the pointer does.
std::optional<DebugParamBindings> bindMsvcIndirectResultParams(
    Arch A, BinaryFormat F, const FunctionSym &Signature,
    llvm::ArrayRef<RecoveredParamSite> Sites, const DebugContext *Dbg);

/// Whether the convention passes a parameter of \p Type as the address of a
/// copy, wherever the parameter is.
bool passesAddressOfCopy(Arch A, BinaryFormat F, const TypeRef &Type);

/// Whether a call of \p Callee that passes \p Passed arguments passes each one
/// that \p Dbg states of its calls, the address of room for its result among
/// them.
bool passesStatedArguments(const DebugContext *Dbg, const FunctionSym &Callee,
                           size_t Passed);

/// The type of what a recovered parameter holds by \p Binding: the debug
/// parameter's, or a pointer to it where it is the address of a copy.  Null
/// where it holds a piece of the parameter.
TypeRef boundParamType(const FunctionSym &Signature,
                       const DebugParamBinding &Binding);

/// The member of a record parameter that the piece \p Binding holds, or that
/// is all of a record C cannot take by value, where one member is exactly
/// the piece's bytes: its path as a name spells it (`len`, `hdr_size`) and
/// its type, through \p Dbg.
struct DebugParamMember {
  std::string Spelled;
  TypeRef Type;
};
std::optional<DebugParamMember>
debugParamMember(const FunctionSym &Signature, const DebugParamBinding &Binding,
                 const DebugContext *Dbg);

/// The type a C heading gives what a recovered parameter holds by
/// \p Binding: the member's that debugParamMember finds, or else
/// boundParamType.
TypeRef heldParamType(const FunctionSym &Signature,
                      const DebugParamBinding &Binding,
                      const DebugContext *Dbg);

/// The name the piece \p Binding of a parameter named \p Name reads as:
/// `<name>_<member>` for a piece of a record one member is (\p Member),
/// else `<name>_<offset>` for a later piece, else \p Name.
std::string debugPieceName(llvm::StringRef Name,
                           const DebugParamBinding &Binding,
                           const std::optional<DebugParamMember> &Member);

/// The name a recovered parameter reads as by \p Binding: `result`, the
/// debug parameter's or its piece's (debugPieceName), or empty.  HighC and
/// LLVM-C name pieces alike.
std::string debugParamName(const FunctionSym &Signature,
                           const DebugParamBinding &Binding,
                           const DebugContext *Dbg);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_DEBUGPARAMBINDING_H

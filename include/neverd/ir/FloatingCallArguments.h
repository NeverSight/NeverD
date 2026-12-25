//===- FloatingCallArguments.h - Scalar FP call carriers --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The complete transport of scalar and dense HFA floating-point signatures.
/// SourceParameterPlacement owns the target's parameter locations.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_FLOATINGCALLARGUMENTS_H
#define NEVERD_IR_FLOATINGCALLARGUMENTS_H

#include "neverd/ir/SourceParameterPlacement.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {

struct FloatingCallArguments {
  /// Scalar bytes in consecutive floating parameter registers.
  std::vector<uint16_t> ParameterBytes;
  /// Result byte width, or zero for void with no return lane.
  uint16_t ReturnBytes = 0;
  /// A dense AAPCS64 HFA result has this many equal FP members; zero denotes
  /// a scalar or void result. ReturnBytes is the complete returned object's
  /// size.
  uint16_t ReturnElements = 0;
  /// For an HFA signature, one count per source parameter: zero for a scalar,
  /// otherwise the number of consecutive Scalars carrying that dense record.
  /// A spilled record keeps its dense member offsets within one stack object.
  std::vector<uint16_t> ParameterElements;
  struct ScalarParameter {
    SourceABICarrierKind Kind = SourceABICarrierKind::None;
    uint64_t Register = 0;
    int64_t StackOffset = 0;
    uint16_t Bytes = 0;
    bool Floating = false;
    bool Pointer = false;
    /// MIPS narrow integer arguments are extended by the caller.
    bool Signed = false;
    bool operator==(const ScalarParameter &) const = default;
  };
  /// Scalar carriers in source order. Empty retains the consecutive
  /// floating-register representation above. Locations come exclusively from
  /// SourceParameterPlacement, including the entry-SP bias of stack values.
  /// An o32 double in a GPR pair occupies one logical entry at its first word.
  std::vector<ScalarParameter> Scalars;
  /// AArch64/x64 integer and pointer results use their native result register;
  /// MIPS results use v0 or the ordered v0/v1 pair, i386 and ARM ones EAX or
  /// r0, or the pair with EDX or r1.
  /// A void call has no result. HFA descriptors keep
  /// their existing ReturnElements and floating element convention.
  NdTypeKind ReturnKind = NdTypeKind::Float;
  bool SignedResult = false;
  /// For a variadic occurrence Scalars includes all promoted actual arguments.
  std::optional<unsigned> FixedCount;
  /// MIPS16 bodies take floating parameters through GPRs; classic entry
  /// stubs and ordinary function pointers retain the platform FP transport.
  /// An o32 scalar FP result defines both f0 and its v0/v1 bit carriers.
  bool MIPS16Parameters = false;
  /// o32 C complex results use two floating components in f0/f2. Preserve
  /// this calling class: an ordinary two-field record has a different ABI.
  bool ReturnComplex = false;
  bool operator==(const FloatingCallArguments &) const = default;
};

/// A complete fixed scalar signature. Consecutive floating registers use the
/// compact ParameterBytes form; mixed classes use source-ordered Scalars,
/// including stack locations. Dense AAPCS64 HFAs preserve their complete
/// parameter groups in registers or on the stack. Other records and special
/// conventions need other adapters. The caller establishes the fixed C ABI.
std::optional<FloatingCallArguments>
floatingCallArguments(Arch A, BinaryFormat F, const TypeRef &ReturnType,
                      llvm::ArrayRef<TypeRef> Parameters,
                      std::optional<unsigned> FixedCount = std::nullopt,
                      InstructionMode EntryMode = InstructionMode::Default);

/// Whether the integer result of \p Signature is no one whole result
/// register, so that a bound call defines a temporary and its result
/// registers read their words of it: any width but a register's on MIPS, and
/// a 64-bit integer in the register pair of i386 or ARM.
bool integerResultInTemporary(Arch A, const FloatingCallArguments &Signature);

struct FloatingCallTypes {
  TypeRef Result;
  std::vector<TypeRef> Parameters;
};

/// Recover the descriptor's logical groups and reclassify them through the
/// target's placement authority. Reject altered carriers or partial groups.
/// This validates a description; the caller still authenticates its origin.
std::optional<FloatingCallTypes>
floatingCallTypes(Arch A, BinaryFormat F,
                  const FloatingCallArguments &Signature);

} // namespace neverd

#endif // NEVERD_IR_FLOATINGCALLARGUMENTS_H

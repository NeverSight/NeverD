//===- CILCode.h - The instructions of a CIL method -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a method's CIL (ECMA-335 partition III): each instruction with its
/// operand, the stack height before it as the verification algorithm
/// computes it (III.1.7.5), its branch targets, and whether control reaches
/// it. Prefixes belong to the instruction they precede. A body whose
/// heights disagree where paths meet, or that branches into an instruction,
/// fails with where and why.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_CIL_CILCODE_H
#define NEVERD_LOADER_CIL_CILCODE_H

#include "neverd/loader/CIL/CILMetadata.h"
#include "neverd/loader/CIL/CILSignature.h"
#include "neverd/loader/VMInstructionBudget.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <vector>

namespace neverd::cil {

/// An instruction's encoding: one byte, or 0xFE then one as 0xFExx.
using Opcode = uint16_t;

/// The name ECMA-335 gives \p Code, or "" for no instruction.
llvm::StringRef opcodeName(Opcode Code);

/// The kind of operand an instruction takes (CILOpcodes.def).
enum class OperandKind : uint8_t {
  None,
  I1,
  I4,
  I8,
  R4,
  R8,
  U1,
  U2,
  Br1,
  Br4,
  Switch,
  Token
};
/// The operand \p Code takes.
OperandKind operandOf(Opcode Code);

/// How control leaves an instruction (CILOpcodes.def).
enum class FlowKind : uint8_t {
  Next,
  Branch,
  Cond,
  Return,
  Throw,
  Call,
  Leave,
  EndHandler,
  Prefix
};
/// How control leaves \p Code.
FlowKind flowOf(Opcode Code);

struct Instruction {
  /// Where it starts in the method's code (its prefixes first).
  uint32_t Offset = 0;
  Opcode Code = 0;
  /// An integer operand, a branch's target offset, or a floating operand's
  /// bits.
  int64_t Integer = 0;
  /// A floating operand.
  double Real = 0;
  /// A token operand.
  uint32_t Token = 0;
  /// A switch's target offsets.
  std::vector<uint32_t> Targets;
  /// The stack height before it.
  uint32_t Height = 0;
  /// Control never reaches it.
  bool Dead = true;
  /// Its prefixes: volatile., tail., readonly., unaligned. (and its
  /// alignment), constrained. (and its type token).
  bool Volatile = false, Tail = false, ReadOnly = false;
  uint8_t Unaligned = 0;
  uint32_t Constrained = 0;
};

struct MethodCode {
  uint32_t Method = 0;
  MethodSig Signature;
  std::vector<SigType> Locals;
  uint16_t MaxStack = 0;
  /// File position of the first instruction (not the method header).
  uint64_t CodeOffset = 0;
  /// The bytes of its code.
  uint32_t CodeSize = 0;
  bool InitLocals = false;
  std::vector<ExceptionClause> Clauses;
  std::vector<Instruction> Instructions;
  /// The index of the instruction at \p Offset, or none.
  std::optional<size_t> at(uint32_t Offset) const;
};

/// The signature of the method a call instruction's token names: a
/// MethodDef, a MemberRef or a MethodSpec's method; or a StandAloneSig for
/// calli. A method of a generic type's instance (a MemberRef of a TypeSpec)
/// takes and gives the instance's arguments where its signature names the
/// type's parameters (!0, II.23.2.12), and a generic method's instance (a
/// MethodSpec) its own where the signature names the method's (!!0): such a
/// signature is no generic method's.
llvm::Expected<MethodSig> calleeSignature(const Metadata &M, uint32_t Token);

/// The code of MethodDef row \p Method.
llvm::Expected<MethodCode>
readMethodCode(const Metadata &M, uint32_t Method,
               VMInstructionBudget *Budget = nullptr);

} // namespace neverd::cil

#endif // NEVERD_LOADER_CIL_CILCODE_H

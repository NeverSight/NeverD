//===- X86AddressIndex.h - Index words of x86 addresses --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The incoming words x86 code adds only as the index of an address, which
/// both parameter-inference layers keep integers.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_MED_X86_X86ADDRESSINDEX_H
#define NEVERD_IR_MED_X86_X86ADDRESSINDEX_H

#include "neverd/ir/med/MedIR.h"

#include <vector>

namespace neverd {

/// The incoming words of \p Func that x86 accesses add only as the index of
/// their address. `movzx eax, byte [rdi+rsi]` adds its index register to its
/// base register where it reads memory, its base first: of two incoming
/// words one is the pointer, the base, where compilers keep it, and the
/// other the offset into what it points to. A word the code also uses as a
/// pointer on its own, alone or with a displacement as an address, as the
/// base of another access, or as a branch or call target, is no index, and
/// where only the index is used so the base beside it is the index. A sum
/// another instruction computed says neither, and lists nothing.
///
/// A word added to an address the code holds as a constant, as
/// `movzx eax, byte [table+rcx]` adds one, is the offset into that object
/// and an index too, whether the access reads the sum or a copy of it.
std::vector<MedVar> x86AddressIndexValues(const MedFunc &Func);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86ADDRESSINDEX_H

//===- MedStackGuard.h - Values of a stack protector check ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which values of a function, and which words of its frame, belong to its
/// stack protector.  A protected function copies the thread's stack guard
/// into its frame at entry and compares the two before it returns, leaving
/// for __stack_chk_fail where they differ.  GCC makes the comparison in the
/// return register where that holds no result
/// (`mov rax, [rbp-8]; sub rax, fs:0x28; jne`), and Clang loads the guard
/// there to compare it.  Neither the guard nor anything the check computes
/// from it is a value of the program: no function returns one.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDSTACKGUARD_H
#define NEVERD_IR_MED_MEDSTACKGUARD_H

#include "neverd/Common.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <optional>
#include <set>

namespace neverd {

struct BinaryImage;

/// Whether a load reads the target's complete thread-local stack guard.
bool isThreadStackGuardWord(Arch Target, NdMemoryAddressSpace Space,
                            uint64_t Offset, uint16_t Bytes);

/// The values of one function that its stack protector check makes.
class MedStackGuard {
public:
  MedStackGuard() = default;
  /// Finds the loads of the thread's guard in \p Func and what follows from
  /// them.  The C libraries of x86 Linux and Android keep the guard in the
  /// thread control block, at %fs:0x28 (x86-64) and %gs:0x14 (i386).
  MedStackGuard(const MedFunc &Func, Arch Target);
  /// For linked ARM32 ELF imports and Linux x86 per-CPU guards, require
  /// the saved frame word, the comparison and the terminal failure call.
  MedStackGuard(const MedFunc &Func, const BinaryImage &Image);

  /// Whether the function reads the guard at all.
  bool empty() const { return Values.empty(); }

  /// Whether \p Value is the guard, a copy or a view of it, the difference
  /// or exclusive OR the check makes with it, a merge of nothing else, or a
  /// value only the check reads (the copy the frame kept).
  bool holds(const MedVar &Value) const {
    return !Value.isConst() && Values.count(medValueKey(Value)) != 0;
  }

private:
  void collectThreadGuard(const MedFunc &Func, Arch Target);
  MedValueMap<char> Values;
};

/// The words of \p Func's frame that hold a copy of the guard, as the
/// displacements \p PlaceOf gives the addresses they are read through: each
/// one a branch compares before it leaves for the C library's report of a
/// smashed stack.  Where no name tells that routine, a word is one that takes
/// the thread's guard, on x86, and is compared with it again, if the function
/// ever leaves.
std::set<int64_t> stackGuardWords(
    const MedFunc &Func, const BinaryImage &Image,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> PlaceOf);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDSTACKGUARD_H

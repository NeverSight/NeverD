//===- X86LinuxCall.h - Linked Linux assembly helpers --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86LINUXCALL_H
#define NEVERD_IR_MED_X86_X86LINUXCALL_H

#include "neverd/ir/IntegerCallArguments.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"

#include <memory>
#include <optional>

namespace neverd {
struct BinaryImage;
struct MedFunc;
struct LowFunc;
struct LowBlock;

/// Machine operands of an assembly helper, not a C regparm prefix.
struct X86LinuxCall {
  FixedIntegerCallArguments Arguments;
  uint32_t Preserved = 0;
  std::optional<uint64_t> Result;
  uint16_t ResultBytes = 4;
};

/// One immutable inventory per unchanged image. Only the small set of
/// matched helper targets and authenticated paravirt sites is indexed.
struct X86LinuxCalls {
  llvm::DenseMap<va_t, X86LinuxCall> Direct;
  llvm::DenseSet<va_t> Pairs;
  struct Paravirt {
    va_t Slot;
    va_t Native;
    bool ReturnsFlags;
  };
  llvm::DenseMap<va_t, Paravirt> IRQSites;
  llvm::DenseMap<va_t, FixedIntegerCallArguments> WideSlots;

  /// An indirect call keeps its actual target. Only the carrier contract
  /// belongs to the storage from which the pointer was loaded.
  const FixedIntegerCallArguments *
  wideSlotCall(const BinaryImage &Image, const LowFunc &Func,
               const LowBlock &Block, size_t Index, std::optional<va_t> Slot,
               size_t &Work) const;
};

std::shared_ptr<const X86LinuxCalls> x86LinuxCalls(const BinaryImage &Image);

/// Bind only the machine inputs of a proved Linux exchange. Unknown protocols
/// retain every implicit input. The original native effect stays in the IR.
void bindX86LinuxExchanges(const BinaryImage &Image, MedFunc &Func);

/// After binding actual call operands, the unread high bytes of a
/// byte or word merge no longer require the previous whole register.
void foldI386UnreadMerges(MedFunc &Func);

} // namespace neverd

#endif

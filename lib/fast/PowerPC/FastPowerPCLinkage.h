//===- FastPowerPCLinkage.h - PowerPC ELF calls --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognize PowerPC calls by their reaching descriptor fields and r2.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_POWERPC_FASTPOWERPCLINKAGE_H
#define NEVERD_LIB_FAST_POWERPC_FASTPOWERPCLINKAGE_H

#include "../FastValue.h"

#include "neverd/ArchSupport.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/PPC64FunctionDescriptor.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>

namespace neverd::fast {

/// Recover a Cell PPU function value from the two fields that reached
/// the branch. A write or call since either load ends its memory order.
inline Value cellPPUDescriptor(const ValueGraph &Values, Value Target,
                               Value TOC, uint32_t Order) {
  auto addressOf = [&](Value Extended) {
    if (Extended == NoValue || !Values.isOperation(Extended, NdOp::INT_ZEXT) ||
        Values.node(Extended).Size != ppc_elf::WordSize)
      return NoValue;
    const auto &Load = Values.node(Values.node(Extended).A);
    return Load.Kind == ValueKind::Load && Load.B == Order &&
                   Load.Size == ppc_elf::CellDescriptorFieldSize &&
                   Load.Aux ==
                       static_cast<uint8_t>(NdMemoryAddressSpace::Default)
               ? Load.A
               : NoValue;
  };
  const Value Base = addressOf(Target);
  const Value Address = addressOf(TOC);
  if (Base == NoValue || Address == NoValue ||
      !Values.isOperation(Address, NdOp::INT_ADD))
    return NoValue;
  const auto &Add = Values.node(Address);
  return Add.A == Base &&
                 Values.asConstant(Add.B) == ppc_elf::CellDescriptorFieldSize
             ? Base
             : NoValue;
}

/// When an incoming descriptor in r3 is called with a copy of r4 in
/// r3, the callee sees the same argument in both positions. Either
/// position can be read. Require the exact two inputs from one block.
inline bool cellPPUForwardsPair(const ValueGraph &Values,
                                llvm::ArrayRef<uint32_t> Cells, Value Target,
                                llvm::ArrayRef<Value> Args) {
  if (Cells.size() < 2 || Args.size() < 2 || Args[0] != Args[1])
    return false;
  const auto &Callee = Values.node(Target);
  const auto &Source = Values.node(Args[0]);
  return Callee.Kind == ValueKind::Entry && Callee.A == Cells[0] &&
         Source.Kind == ValueKind::Entry && Source.A == Cells[1] &&
         Source.B == Callee.B;
}

/// The veneer names its import only with this incoming r2. The dynamic
/// relocation binds an inline descriptor, whose address is not a code target.
inline std::optional<va_t> descriptorImportTOC(const BinaryImage &Image,
                                               va_t Address) {
  if (!isPowerPC64ELFv1(Image.Arch))
    return std::nullopt;
  const auto It = Image.PPC64LinkageStubs.find(Address);
  if (It == Image.PPC64LinkageStubs.end() || It->second.Target != Address ||
      It->second.IncomingTOC == InvalidVA || !Image.findImportStubAt(Address))
    return std::nullopt;
  return It->second.IncomingTOC;
}

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_POWERPC_FASTPOWERPCLINKAGE_H

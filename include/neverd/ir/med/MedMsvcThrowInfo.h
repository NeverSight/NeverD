//===- MedMsvcThrowInfo.h - Microsoft throw arguments -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resolve the descriptor operand for a Microsoft throw in MedIR. The session
/// needs its callbacks before selecting bodies and the LLVM source path needs
/// the same descriptor when it builds the translated exception tables.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDMSVCTHROWINFO_H
#define NEVERD_IR_MED_MEDMSVCTHROWINFO_H

#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedIR.h"

#include <optional>

namespace neverd {

/// A read-only view of a function. The caller identifies the throw routine
/// and checks the image table. Null is a rethrow and has no descriptor.
class MsvcThrowInfoAddresses {
  const MedFunc &Function;
  unsigned PointerSize;
  std::optional<MedValueMap<va_t>> Addresses;

public:
  MsvcThrowInfoAddresses(const MedFunc &Function, unsigned PointerSize)
      : Function(Function), PointerSize(PointerSize) {}

  std::optional<va_t> address(const MedCallInfo &Call) {
    if (Call.Args.size() != 2 || Call.Args[1].Size != PointerSize)
      return std::nullopt;
    const auto &Arg = Call.Args[1];
    const auto Descriptor = [](const MedVar &V) {
      return V.ConstVal &&
             V.Provenance != ConstantAddressProvenance::AddressFragment;
    };
    if (Arg.isConst())
      return Descriptor(Arg) ? std::optional<va_t>(Arg.ConstVal) : std::nullopt;

    // Fixed prototypes can leave the argument in its ABI register. Do not
    // rewrite the operands of a function with exceptional control flow.
    if (!Addresses) {
      Addresses.emplace();
      forEachInvariantConstant(
          Function, [&](const MedVar &Value, const MedVar &Constant) {
            if (Value.Size == PointerSize && Descriptor(Constant))
              Addresses->try_emplace(medValueKey(Value), Constant.ConstVal);
          });
    }
    const auto It = Addresses->find(medValueKey(Arg));
    if (It == Addresses->end())
      return std::nullopt;
    return It->second;
  }
};

} // namespace neverd

#endif // NEVERD_IR_MED_MEDMSVCTHROWINFO_H

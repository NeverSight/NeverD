//===- RegistrationProcessStorage.h - PE32 source store origins -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Trace addresses through physical register definitions and caller arguments.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONPROCESSSTORAGE_H
#define NEVERD_IR_LOW_X86_REGISTRATIONPROCESSSTORAGE_H

#include "RegistrationProcessGraph.h"

#include <compare>

namespace neverd::registration_state {
struct ProcessPointer {
  enum Kind { Scalar, Image, Frame, CRTThreadWord } Storage = Scalar;
  va_t Owner = 0;
  int64_t Offset = 0;
  auto operator<=>(const ProcessPointer &) const = default;
};
using ProcessPointers = std::set<ProcessPointer>;

/// Caller-bound origins for one unchanged code graph. Frame coordinates
/// require the owning physical EBP. Private pointer spills and incoming
/// argument words are dependencies: every intervening write must be checked
/// against them before publishing a memory-effect result.
class ProcessPointerOrigins {
public:
  ProcessPointerOrigins(const BinaryImage &Image, const PE32ProcessGraph &Graph,
                        size_t &Work);
  std::optional<ProcessPointers> reg(va_t PC, x86_reg Register);
  std::optional<ProcessPointers> argumentAt(va_t Call, int32_t Offset);
  /// Addresses used by an explicit flat memory operand. The caller handles
  /// ESP, segmented memory, widths and the effects of implicit stack accesses.
  std::optional<ProcessPointers> address(va_t PC, const cs_x86_op &Operand);
  const std::set<std::pair<va_t, int32_t>> &pointerCells() const {
    return PointerCells;
  }

private:
  using Key = std::tuple<va_t, int32_t, unsigned>;
  std::optional<ProcessPointers> resolve(Key Query);
  std::optional<ProcessPointers> operand(va_t PC, unsigned Index, bool Address);
  std::optional<ProcessPointers> local(va_t PC, int32_t Offset);
  std::optional<ProcessPointers> definition(va_t PC, x86_reg Register);
  std::optional<ProcessPointers> incoming(va_t Owner, int32_t Offset, bool ECX);
  bool initializedBeforeScopes(va_t Owner, int32_t Offset) const;
  bool add(ProcessPointers &To,
           const std::optional<ProcessPointers> &From) const;
  bool charge(size_t Amount) const;
  const BinaryImage &Image;
  const PE32ProcessGraph &Graph;
  size_t &Work;
  bool Indexed = false;
  std::map<std::pair<va_t, int32_t>, std::vector<va_t>> Stores;
  std::set<std::pair<va_t, int32_t>> PointerCells;
  std::set<Key> Active;
  std::map<Key, std::optional<ProcessPointers>> Known;
};
} // namespace neverd::registration_state
#endif

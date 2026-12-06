//===- RegistrationSourceCall.h - PE32 source call binding ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONSOURCECALL_H
#define NEVERD_IR_LOW_X86_REGISTRATIONSOURCECALL_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct LowBlock;
struct LowInstructionBoundary;
struct LowOp;

namespace registration_state {

/// Repeated queries in a single immutable function share its operation
/// ownership and instruction partitions. Entering a nested solve restores
/// the enclosing scope on exit.
class RegistrationSourceCallScope {
public:
  RegistrationSourceCallScope(const BinaryImage &Image,
                              const LowFunc &Function);
  ~RegistrationSourceCallScope();
  RegistrationSourceCallScope(const RegistrationSourceCallScope &) = delete;
  RegistrationSourceCallScope &
  operator=(const RegistrationSourceCallScope &) = delete;
  const BinaryImage &Image;
  const LowFunc &Function;
  std::pair<const LowBlock *, size_t> find(const LowOp &Op, size_t &Work);
  bool valid(const LowBlock &Block, size_t &Work);

private:
  RegistrationSourceCallScope *Previous;
  bool Indexed = false;
  std::map<const LowOp *, std::pair<const LowBlock *, size_t>> Sites;
  std::map<const LowBlock *, bool> Valid;
};

/// Authenticate one owned direct E8 occurrence and its immutable bytes. This
/// grants no callee effects, stack cleanup, return or exception authority.
const LowInstructionBoundary *
checkedRegistrationDirectCall(const BinaryImage &Image, const LowFunc &Function,
                              const LowOp &Op, size_t &Work);

/// Preferred image address returned in EAX by a physical near call to a
/// relocated MOV EAX,imm32 / RET leaf, optionally enclosed by an EBP frame.
/// The result describes the pointer; any use of its pointee needs its own
/// proof.
std::optional<uint32_t>
checkedRegistrationDataAddressReturn(const BinaryImage &Image,
                                     const LowFunc &Function, const LowOp &Op,
                                     size_t &Work);

} // namespace registration_state
} // namespace neverd

#endif

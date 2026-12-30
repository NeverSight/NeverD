//===- LinuxKernelPortIO.cpp - Guest Linux port I/O replay ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Consume explicit scalar transactions only after a kernel instruction or
/// logic_pio helper has stopped the CPU. No host ports or devices are used.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

unsigned width(llvm::StringRef Name) {
  return llvm::StringSwitch<unsigned>(Name)
      .Cases({"inb", "outb"}, 1)
      .Cases({"inw", "outw"}, 2)
      .Cases({"inl", "outl"}, 4)
      .Default(0);
}

uint64_t mask(unsigned Bytes) { return (uint64_t(1) << (Bytes * 8)) - 1; }

} // namespace

llvm::Expected<KernelPortIO> KernelPortIO::decode(const j::Value &Input) {
  const auto *Rows = Input.getAsArray();
  if (!Rows || Rows->empty() || Rows->size() > 4096)
    return failure("port_io requires 1 to 4096 transactions");
  KernelPortIO Result;
  for (const auto &Item : *Rows) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return failure("expected a port_io transaction");
    if (auto E = keys(*Row, {"op", "port", "value"}))
      return std::move(E);
    auto Op = Row->getString("op").value_or("");
    const unsigned Bytes = width(Op);
    if (!Bytes)
      return failure("unsupported port_io operation");
    auto Port = number(Row->get("port"), "port");
    if (!Port)
      return Port.takeError();
    auto Value = number(Row->get("value"), "value");
    if (!Value)
      return Value.takeError();
    if (*Port > 65536 - Bytes || *Value > mask(Bytes))
      return failure("port_io range or value exceeds the transfer width");
    Result.Transactions.push_back(
        {Op.starts_with("in"), Bytes, uint16_t(*Port), uint32_t(*Value)});
  }
  return Result;
}

j::Object KernelPortIO::report() const {
  return j::Object{
      {"transactions", "0x" + llvm::utohexstr(Transactions.size())},
      {"consumed", "0x" + llvm::utohexstr(Next)}};
}

llvm::Expected<uint32_t> KernelPortIO::match(bool Input, unsigned Bytes,
                                             uint64_t Port,
                                             uint64_t Value) const {
  if (Next == Transactions.size())
    return failure("port_io transactions exhausted");
  const auto &T = Transactions[Next];
  if (T.Input != Input || T.Port != Port || T.Bytes != Bytes ||
      (!Input && T.Value != (Value & mask(Bytes))))
    return failure("port_io transaction mismatch at index " +
                   llvm::Twine(Next));
  return T.Value;
}

llvm::Error KernelPortIO::logic(ExecutionBackend &CPU, const IntegerABI &ABI,
                                llvm::StringRef Name, uint64_t First,
                                uint64_t Second) {
  // lib/logic_pio.c takes an unsigned long address, not a truncated DX.
  const auto Bytes = width(Name);
  if (!Bytes || CPU.architecture() != GuestArchitecture::AArch64)
    return failure("unsupported logic_pio helper");
  const bool Input = Name.starts_with("in");
  auto Value = match(Input, Bytes, Input ? First : Second, First);
  if (!Value)
    return Value.takeError();
  if (Input)
    if (auto E = CPU.writeRegister(ABI.info().Result, {*Value, 0}))
      return E;
  ++Next;
  return llvm::Error::success();
}

llvm::Error KernelPortIO::execute(ExecutionBackend &CPU,
                                  const KernelX86Instruction &I, uint64_t &PC) {
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  uint16_t Port;
  if (I.Immediate)
    Port = *I.Immediate;
  else {
    auto DX = CPU.readRegister(I386 ? CPURegister::X86EDX : CPURegister::X64DX);
    if (!DX)
      return DX.takeError();
    Port = uint16_t((*DX)[0]);
  }
  const auto AX = I386 ? CPURegister::X86EAX : CPURegister::X64AX;
  auto Accumulator = CPU.readRegister(AX);
  if (!Accumulator)
    return Accumulator.takeError();
  const bool Input = I.Operation == KernelX86Instruction::Kind::In;
  auto Value = match(Input, I.Bytes, Port, (*Accumulator)[0]);
  if (!Value)
    return Value.takeError();
  if (Input) {
    // Byte and word reads preserve the upper accumulator. Writing EAX
    // clears the upper half in long mode. Neither direction changes flags.
    const uint64_t High = I.Bytes == 4 ? 0 : (*Accumulator)[0] & ~mask(I.Bytes);
    if (auto E = CPU.writeRegister(AX, {High | *Value, 0}))
      return E;
  }
  if (auto E = I.advance(CPU, PC))
    return E;
  ++Next;
  return llvm::Error::success();
}

} // namespace neverd::emulation::linux_supervisor

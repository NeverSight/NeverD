//===- LinuxKernelSMBus.cpp - Observed Linux SMBus transfers -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay the scalar and block wrappers in drivers/i2c/i2c-core-smbus.c.
/// No adapter, client object or device registers are accessed on the host.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using Protocol = SMBusTransaction::Protocol;
namespace j = llvm::json;

constexpr uint8_t BlockMax = 32; // I2C_SMBUS_BLOCK_MAX
constexpr size_t MaxTransactions = 4096;

template <typename T>
llvm::Error field(const j::Object &O, llvm::StringRef Name, T &Out,
                  uint64_t Max) {
  auto N = number(O.get(Name), Name);
  if (!N)
    return N.takeError();
  if (*N > Max)
    return failure("smbus " + Name + " is out of range");
  Out = static_cast<T>(*N);
  return llvm::Error::success();
}

llvm::Error decode(const j::Object &O, SMBusTransaction &T, bool I386) {
  if (auto E = keys(O, {"op", "client", "command", "value", "length",
                        "bytes_hex", "errno"}))
    return E;
  auto Op = O.getString("op").value_or("");
  const auto Name = Op;
  T.IsRead = Op.consume_front("read_");
  if (!T.IsRead && !Op.consume_front("write_"))
    return failure("unsupported smbus direction");
  if (Op == "byte")
    T.Kind = Protocol::Byte;
  else if (Op == "byte_data")
    T.Kind = Protocol::ByteData;
  else if (Op == "word_data")
    T.Kind = Protocol::WordData;
  else if (Op == "block_data")
    T.Kind = Protocol::Block;
  else if (Op == "i2c_block_data")
    T.Kind = Protocol::I2CBlock;
  else
    return failure("unsupported smbus protocol");
  T.Function = ("i2c_smbus_" + Name).str();
  if (auto E =
          field(O, "client", T.Client, (I386 ? UINT32_MAX : UINT64_MAX) - 4095))
    return E;
  if (!T.Client)
    return failure("smbus requires a non-null client handle");
  if (T.Kind != Protocol::Byte) {
    if (auto E = field(O, "command", T.Command, UINT8_MAX))
      return E;
  } else if (O.get("command"))
    return failure("smbus byte transfers have no command");
  if (O.get("errno")) {
    if (auto E = field(O, "errno", T.Error, 4095))
      return E;
    if (!T.Error)
      return failure("smbus errno must be positive");
  }
  if (T.Kind == Protocol::I2CBlock && T.IsRead) {
    if (auto E = field(O, "length", T.Length, BlockMax))
      return E;
  } else if (O.get("length"))
    return failure("only read_i2c_block_data takes an observed length");
  if (T.IsRead && T.Error) {
    if (O.get("value") || O.get("bytes_hex"))
      return failure("failed smbus reads have no result data");
    return llvm::Error::success();
  }
  if (T.Kind != Protocol::Block && T.Kind != Protocol::I2CBlock) {
    if (O.get("bytes_hex"))
      return failure("scalar smbus transfers require a value");
    return field(O, "value", T.Value,
                 T.Kind == Protocol::WordData ? UINT16_MAX : UINT8_MAX);
  }
  const auto H = O.getString("bytes_hex");
  if (O.get("value") || !H || H->size() > BlockMax * 2 || H->size() % 2 ||
      !llvm::all_of(*H, llvm::isHexDigit))
    return failure("smbus block requires bytes_hex of at most 32 bytes");
  if (T.IsRead && T.Kind == Protocol::I2CBlock && H->size() / 2 > T.Length)
    return failure("smbus response exceeds requested length");
  const auto Bytes = llvm::fromHex(*H);
  T.Bytes.assign(Bytes.begin(), Bytes.end());
  if (!T.IsRead)
    T.Length = static_cast<uint8_t>(T.Bytes.size());
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::vector<SMBusTransaction>>
decodeSMBus(const llvm::json::Value &Input, bool I386) {
  const auto *Records = Input.getAsArray();
  if (!Records || Records->empty() || Records->size() > MaxTransactions)
    return failure("smbus needs 1 to 4096 ordered transactions");
  std::vector<SMBusTransaction> Result;
  Result.reserve(Records->size());
  for (const auto &Record : *Records) {
    const auto *O = Record.getAsObject();
    if (!O)
      return failure("expected an smbus transaction object");
    if (auto E = decode(*O, Result.emplace_back(), I386))
      return std::move(E);
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::smbusCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                          llvm::StringRef Name, uint64_t Client, uint8_t Second,
                          uint64_t Third) {
  if (NextSMBusAccess == SMBus.size())
    return failure("smbus observations exhausted at " + Name);
  const auto &T = SMBus[NextSMBusAccess];
  auto Mismatch = [&](llvm::StringRef Field) {
    return failure(Name + " differs from smbus transaction " +
                   llvm::Twine(NextSMBusAccess) + " at " + Field);
  };
  if (Name != T.Function)
    return Mismatch("op");
  if (Client != T.Client)
    return Mismatch("client");
  if (T.Kind != Protocol::Byte && Second != T.Command)
    return Mismatch("command");
  uint32_t Result = T.IsRead ? T.Value : 0;
  if (T.Kind == Protocol::Block || T.Kind == Protocol::I2CBlock) {
    // SMBus block reads have no length parameter. The other three
    // wrappers clamp a u8 count before passing data to the adapter.
    uint64_t Buffer = Third;
    if (!T.IsRead || T.Kind == Protocol::I2CBlock) {
      if (std::min(uint8_t(Third), BlockMax) != T.Length)
        return Mismatch("length");
      // The buffer follows the three regparm arguments on the i386 stack.
      auto SP = CPU.readRegister(ABI.info().StackPointer);
      if (!SP)
        return SP.takeError();
      auto Fourth = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!Fourth)
        return Fourth.takeError();
      Buffer = *Fourth;
    }
    if (T.IsRead) {
      if (!T.Error) {
        if (auto E = store(CPU, Buffer, T.Bytes))
          return std::move(E);
        Result = static_cast<uint32_t>(T.Bytes.size());
      }
    } else {
      // Linux copies write data even when the adapter later returns errno.
      auto Matched = matchesInput(CPU, Buffer, T.Bytes, "smbus");
      if (!Matched)
        return Matched.takeError();
      if (!*Matched)
        return Mismatch("bytes_hex");
    }
  } else if (!T.IsRead) {
    const uint16_t Value = T.Kind == Protocol::Byte       ? Second
                           : T.Kind == Protocol::WordData ? uint16_t(Third)
                                                          : uint8_t(Third);
    if (Value != T.Value)
      return Mismatch("value");
  }
  ++NextSMBusAccess;
  return T.Error ? uint32_t(0) - T.Error : Result;
}
} // namespace neverd::emulation::linux_supervisor

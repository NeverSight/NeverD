//===- LinuxKernelI2C.cpp - Observed Linux I2C message transfers
//-----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match the driver's call to drivers/i2c/i2c-core-base.c. The observations
/// describe whole transfers, including combined writes and repeated reads.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace limits::emulation;
using namespace llvm::support::endian;
namespace j = llvm::json;
using Message = I2CTransaction::Message;

constexpr size_t MaxMessages = 64;
constexpr uint16_t TenBit = 0x0010;
constexpr uint16_t AllowedFlags = 0xfe11; // include/uapi/linux/i2c.h

llvm::Error field(const j::Object &O, llvm::StringRef Key, uint16_t &Dest,
                  uint16_t Max = UINT16_MAX) {
  auto N = number(O.get(Key), Key);
  if (!N)
    return N.takeError();
  if (*N > Max)
    return failure("i2c " + Key + " is out of range");
  Dest = static_cast<uint16_t>(*N);
  return llvm::Error::success();
}

llvm::Error message(const j::Object &O, Message &M, bool Wrapper,
                    bool Completed, uint64_t &Budget) {
  if (auto E = field(O, "flags", M.Flags))
    return E;
  if (M.Flags & ~AllowedFlags)
    return failure("unsupported i2c flags");
  if (!Wrapper)
    if (auto E = field(O, "address", M.Address, M.Flags & TenBit ? 1023 : 127))
      return E;
  if (auto E = field(O, "length", M.Length))
    return E;
  // RECV_LEN adds a block of 1..32 bytes to the count byte and optional
  // packet error code. The adapter updates the caller's message length.
  if (M.receiveLength() && (!M.input() || (M.Length != 1 && M.Length != 2)))
    return failure("i2c RECV_LEN requires a read with initial length 1 or 2");
  if (M.input() && !Completed) {
    if (O.get("bytes_hex"))
      return failure("uncompleted i2c reads cannot supply bytes_hex");
    return llvm::Error::success();
  }
  const auto H = O.getString("bytes_hex");
  if (!H || H->size() % 2 ||
      (M.receiveLength() ? H->size() < 4 || H->size() > 68
                         : H->size() / 2 != M.Length) ||
      !llvm::all_of(*H, llvm::isHexDigit))
    return failure("invalid i2c bytes_hex or length");
  if (H->size() / 2 > Budget)
    return failure("i2c transfer budget exceeded");
  const auto Bytes = llvm::fromHex(*H);
  M.Bytes.assign(Bytes.begin(), Bytes.end());
  if (M.receiveLength() &&
      (!M.Bytes.front() || M.Bytes.front() > 32 ||
       M.Bytes.size() != size_t(M.Length) + M.Bytes.front()))
    return failure("invalid i2c RECV_LEN block size");
  Budget -= M.Bytes.size();
  return llvm::Error::success();
}

llvm::Error decode(const j::Object &O, I2CTransaction &T, bool I386,
                   uint64_t &Budget) {
  const auto Op = O.getString("op").value_or("");
  const bool Wrapper = Op == "buffer_flags";
  const auto *Rows = O.getArray("messages");
  if (Wrapper) {
    if (auto E = keys(O, {"op", "client", "flags", "length", "bytes_hex",
                          "completed", "errno"}))
      return E;
    T.Function = "i2c_transfer_buffer_flags";
  } else {
    if (Op != "transfer" && Op != "transfer_unlocked")
      return failure("unsupported i2c operation");
    if (auto E = keys(O, {"op", "adapter", "messages", "completed", "errno"}))
      return E;
    T.Function = Op == "transfer" ? "i2c_transfer" : "__i2c_transfer";
    if (!Rows || Rows->empty() || Rows->size() > MaxMessages)
      return failure("i2c transfer requires 1 to 64 messages");
  }
  const auto Key = Wrapper ? "client" : "adapter";
  auto Handle = number(O.get(Key), Key);
  if (!Handle)
    return Handle.takeError();
  if (!*Handle || *Handle > (I386 ? UINT32_MAX : UINT64_MAX) - 4095)
    return failure(llvm::Twine("i2c requires a non-null, non-error ") + Key);
  T.Handle = *Handle;
  const uint16_t Count = Wrapper ? 1 : uint16_t(Rows->size());
  if (O.get("errno")) {
    if (auto E = field(O, "errno", T.Error, 4095))
      return E;
    if (!T.Error || O.get("completed"))
      return failure("i2c errno must be positive and excludes completed");
  } else if (O.get("completed")) {
    if (auto E = field(O, "completed", T.Completed, Count))
      return E;
  } else {
    T.Completed = Count;
  }
  T.Messages.resize(Count);
  for (size_t I = 0; I < Count; ++I) {
    const auto *Item = Wrapper ? &O : (*Rows)[I].getAsObject();
    if (!Item)
      return failure("expected an i2c message object");
    if (!Wrapper)
      if (auto E = keys(*Item, {"address", "flags", "length", "bytes_hex"}))
        return E;
    if (auto E =
            message(*Item, T.Messages[I], Wrapper, I < T.Completed, Budget))
      return E;
  }
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::vector<I2CTransaction>>
decodeI2C(const llvm::json::Value &Input, bool I386) {
  const auto *A = Input.getAsArray();
  if (!A || A->empty() || A->size() > 4096)
    return failure("i2c requires 1 to 4096 transactions");
  std::vector<I2CTransaction> Result;
  uint64_t Budget = kLinuxKernelMaxServiceBytes;
  for (const auto &V : *A) {
    const auto *O = V.getAsObject();
    if (!O)
      return failure("expected an i2c transaction object");
    if (auto E = decode(*O, Result.emplace_back(), I386, Budget))
      return std::move(E);
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::i2cCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                        llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args) {
  if (NextI2CAccess == I2C.size())
    return failure("i2c observations exhausted at " + Name);
  const auto &T = I2C[NextI2CAccess];
  const bool Wrapper = Name == "i2c_transfer_buffer_flags";
  auto Mismatch = [&](const llvm::Twine &Field) {
    return failure(Name + " differs from i2c transaction " +
                   llvm::Twine(NextI2CAccess) + " at " + Field);
  };
  if (Name != T.Function)
    return Mismatch("op");
  if (Args[0] != T.Handle)
    return Mismatch(Wrapper ? "client" : "adapter");

  const bool I386 = ABI.info().Architecture == GuestArchitecture::X86;
  // i2c_msg has three u16 members followed by a pointer aligned to 4
  // or 8 bytes. Ignore the alignment padding, including on i386.
  const size_t Stride = I386 ? 12 : 16;
  llvm::SmallVector<uint8_t, 32> Array;
  if (Wrapper) {
    if (uint32_t(Args[2]) != T.Messages.front().Length)
      return Mismatch("length");
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Flags = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Flags)
      return Flags.takeError();
    if (uint16_t(*Flags) != T.Messages.front().Flags)
      return Mismatch("flags");
  } else {
    if (uint32_t(Args[2]) != T.Messages.size())
      return Mismatch("message count");
    Array.resize(Stride * T.Messages.size());
    if (Array.size() > kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    auto Readable = CPU.canAccess(Args[1], Array.size(), Read);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return failure("i2c message array is not readable");
    if (auto E = CPU.read(Args[1], Array))
      return std::move(E);
    Transferred += Array.size();
  }

  auto Overlaps = [](uint64_t A, size_t NA, uint64_t B, size_t NB) {
    return A < B ? B - A < NA : A - B < NB;
  };
  // Validate every descriptor and outgoing buffer before publishing any
  // response. A register address may be sent from the same buffer used
  // for the following read. A subsequent write depending on a prior read
  // cannot be matched from the pre-transfer image.
  llvm::SmallVector<BackingPatch, 4> Outputs;
  for (size_t I = 0; I < T.Messages.size(); ++I) {
    const auto &M = T.Messages[I];
    auto Diff = [&](llvm::StringRef Field) {
      return Mismatch("message " + llvm::Twine(I) + " " + Field);
    };
    const size_t Start = I * Stride;
    uint64_t Buffer = Args[1];
    if (!Wrapper) {
      const auto *P = Array.data() + Start;
      if (read16le(P) != M.Address)
        return Diff("address");
      if (read16le(P + 2) != M.Flags)
        return Diff("flags");
      if (read16le(P + 4) != M.Length)
        return Diff("length");
      Buffer = I386 ? read32le(P + 8) : read64le(P + 8);
    }
    if (M.Bytes.empty())
      continue;
    if (!M.input()) {
      for (const auto &Out : Outputs)
        if (Overlaps(Buffer, M.Bytes.size(), Out.Address, Out.Bytes.size()))
          return failure("i2c output depends on a preceding read");
      auto Match = matchesInput(CPU, Buffer, M.Bytes, "i2c");
      if (!Match)
        return Match.takeError();
      if (!*Match)
        return Diff("bytes_hex");
      continue;
    }
    if (!Wrapper && Overlaps(Buffer, M.Bytes.size(), Args[1], Array.size()))
      return failure("i2c read overlaps the message array");
    Outputs.push_back({Buffer, M.Bytes});
    if (!Wrapper && M.receiveLength()) {
      auto *Length = Array.data() + Start + 4;
      write16le(Length, uint16_t(M.Bytes.size()));
      Outputs.push_back({Args[1] + Start + 4, {Length, 2}});
    }
  }
  if (auto E = storePatches(CPU, Outputs))
    return std::move(E);
  ++NextI2CAccess;
  if (T.Error)
    return uint32_t(0) - T.Error;
  // The client wrapper turns a successful single message into a byte count.
  return Wrapper && T.Completed ? T.Messages.front().Length : T.Completed;
}
} // namespace neverd::emulation::linux_supervisor

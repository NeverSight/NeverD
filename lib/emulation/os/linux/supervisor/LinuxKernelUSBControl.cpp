//===- LinuxKernelUSBControl.cpp - Observed USB control transfers --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay guest usb_control_msg and its synchronous wrappers. All setup
/// fields and data come from the guest or the supplied observations.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

template <class T>
llvm::Error field(const j::Object &O, llvm::StringRef Key, T &Dest,
                  uint64_t Max) {
  auto N = number(O.get(Key), Key);
  if (!N)
    return N.takeError();
  if (*N > Max)
    return failure("usb_control " + Key + " is out of range");
  Dest = static_cast<T>(*N);
  return llvm::Error::success();
}

llvm::Error decode(const j::Object &O, USBControlTransaction &T, bool I386) {
  if (auto E =
          keys(O, {"op", "device", "pipe", "endpoint", "request",
                   "request_type", "value", "index", "length", "timeout_ms",
                   "memflags", "bytes_hex", "transferred", "errno"}))
    return E;
  const auto Op = O.getString("op").value_or("");
  const bool Raw = Op == "msg";
  const bool Recv = Op == "recv";
  if (!Raw && !Recv && Op != "send")
    return failure("usb_control op must be msg, send or recv");
  T.Function = Raw ? "usb_control_msg" : ("usb_control_msg_" + Op).str();
  if (auto E = field(O, "device", T.Device,
                     (I386 ? uint64_t(UINT32_MAX) : UINT64_MAX) - 4095))
    return E;
  if (!T.Device)
    return failure("usb_control requires a non-null device");
  if (auto E = field(O, "request", T.Request, UINT8_MAX))
    return E;
  if (auto E = field(O, "request_type", T.RequestType, UINT8_MAX))
    return E;
  if (auto E = field(O, "value", T.Value, UINT16_MAX))
    return E;
  if (auto E = field(O, "index", T.Index, UINT16_MAX))
    return E;
  if (auto E = field(O, "length", T.Length, UINT16_MAX))
    return E;
  if (auto E = field(O, "timeout_ms", T.Timeout, INT32_MAX))
    return E;
  if (Raw) {
    if (auto E = field(O, "pipe", T.PipeOrEndpoint, UINT32_MAX))
      return E;
    // include/linux/usb.h encodes the direction in bit 7, device in
    // bits 8..14, endpoint in 15..18 and PIPE_CONTROL in the top two.
    if (O.get("endpoint") || O.get("memflags") ||
        (T.PipeOrEndpoint & ~0x7ff80u) != 0x80000000u ||
        (T.Length && bool(T.PipeOrEndpoint & 0x80) != T.input()))
      return failure("invalid usb_control pipe, direction or wrapper fields");
  } else {
    if (O.get("pipe") || T.input() != Recv || (Recv && !T.Length))
      return failure("invalid usb_control wrapper direction, pipe or length");
    if (auto E = field(O, "endpoint", T.PipeOrEndpoint, 15))
      return E;
    if (auto E = field(O, "memflags", T.MemFlags, UINT32_MAX))
      return E;
  }
  if (O.get("errno")) {
    if (auto E = field(O, "errno", T.Error, 4095))
      return E;
    if (!T.Error)
      return failure("usb_control errno must be positive");
  }
  if (O.get("transferred")) {
    if (!Raw || T.input() || T.Error)
      return failure(
          "usb_control transferred requires a successful output msg");
    if (auto E = field(O, "transferred", T.Transferred, T.Length))
      return E;
  } else {
    T.Transferred = T.Length;
  }
  if (T.input() && T.Error) {
    if (O.get("bytes_hex"))
      return failure("failed usb_control input cannot supply bytes_hex");
    return llvm::Error::success();
  }
  const auto H = O.getString("bytes_hex");
  if (!H || H->size() % 2 || H->size() / 2 > T.Length ||
      (!T.input() && H->size() / 2 != T.Length) ||
      !llvm::all_of(*H, llvm::isHexDigit))
    return failure("invalid usb_control bytes_hex or length");
  const auto Bytes = llvm::fromHex(*H);
  T.Bytes.assign(Bytes.begin(), Bytes.end());
  if (T.input())
    T.Transferred = uint16_t(T.Bytes.size());
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::vector<USBControlTransaction>>
decodeUSBControl(const j::Value &Input, bool I386) {
  const auto *A = Input.getAsArray();
  if (!A || A->empty() || A->size() > 4096)
    return failure("usb_control needs 1 to 4096 ordered transactions");
  std::vector<USBControlTransaction> Result;
  Result.reserve(A->size());
  uint64_t Remaining = limits::emulation::kLinuxKernelMaxServiceBytes;
  for (const auto &V : *A) {
    const auto *O = V.getAsObject();
    if (!O)
      return failure("expected a usb_control transaction object");
    auto &T = Result.emplace_back();
    if (auto E = decode(*O, T, I386))
      return std::move(E);
    if (T.Bytes.size() > Remaining)
      return failure("usb_control transfer budget exceeded");
    Remaining -= T.Bytes.size();
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::usbControlCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                               llvm::StringRef Name,
                               llvm::ArrayRef<uint64_t> Args) {
  const bool Raw = Name == "usb_control_msg";
  const bool Recv = Name == "usb_control_msg_recv";
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  // Arguments 4..10 cross the register/stack boundary differently
  // on regparm(3), SysV AMD64 and AAPCS64.
  uint64_t Tail[7] = {};
  for (unsigned I = 3; I < (Raw ? 9u : 10u); ++I) {
    auto A = ABI.readArgument(CPU, (*SP)[0], I);
    if (!A)
      return A.takeError();
    Tail[I - 3] = *A;
  }
  const auto [Type, Value, Index, Buffer, Length, Timeout, MemFlags] = Tail;
  // drivers/usb/core/message.c rejects these before requesting any I/O.
  if (Recv && (!uint16_t(Length) || !Buffer))
    return uint32_t(-22);
  if (NextUSBControl == USBControl.size())
    return failure("usb_control observations exhausted at " + Name);
  const auto &T = USBControl[NextUSBControl];
  auto Mismatch = [&](llvm::StringRef Field) {
    return failure(Name + " differs from usb_control transaction " +
                   llvm::Twine(NextUSBControl) + " at " + Field);
  };
  if (Name != T.Function)
    return Mismatch("op");
  if (Args[0] != T.Device)
    return Mismatch("device");
  if ((Raw ? uint32_t(Args[1]) : uint8_t(Args[1])) != T.PipeOrEndpoint)
    return Mismatch(Raw ? "pipe" : "endpoint");
  if (uint8_t(Args[2]) != T.Request)
    return Mismatch("request");
  if (uint8_t(Type) != T.RequestType)
    return Mismatch("request_type");
  if (uint16_t(Value) != T.Value)
    return Mismatch("value");
  if (uint16_t(Index) != T.Index)
    return Mismatch("index");
  if (uint16_t(Length) != T.Length)
    return Mismatch("length");
  if (uint32_t(Timeout) != T.Timeout)
    return Mismatch("timeout_ms");
  if (!Raw && uint32_t(MemFlags) != T.MemFlags)
    return Mismatch("memflags");

  uint32_t Result = T.Error ? uint32_t(0) - T.Error : Raw ? T.Transferred : 0;
  if (!T.input() && T.Length) {
    auto Matched = matchesInput(CPU, Buffer, T.Bytes, "usb_control");
    if (!Matched)
      return Matched.takeError();
    if (!*Matched)
      return Mismatch("bytes_hex");
  } else if (T.input() && !T.Error) {
    // recv uses a temporary buffer and publishes only a full response.
    // The direct call returns the actual byte count even on short input.
    if (Recv && T.Transferred != T.Length)
      Result = uint32_t(-121); // -EREMOTEIO
    else if (!T.Bytes.empty())
      if (auto E = store(CPU, Buffer, T.Bytes))
        return std::move(E);
  }
  ++NextUSBControl;
  return Result;
}
} // namespace neverd::emulation::linux_supervisor

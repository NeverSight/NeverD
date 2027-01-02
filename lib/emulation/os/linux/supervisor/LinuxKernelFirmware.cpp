//===- LinuxKernelFirmware.cpp - Guest firmware delivery ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay observed firmware-loader results. Names are compared as bytes.
/// A request never consults a filesystem or triggers a userspace helper.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
constexpr uint64_t MaxRequests = 256, MaxBytes = 16ULL << 20;
// Align data for all supported kernel granules. Reserve a descriptor
// page immediately before it, and a guard page after the data.
constexpr uint64_t Alignment = 64 * 1024;
static_assert(KernelFirmware::Base + MaxBytes +
                  MaxRequests * (Alignment + 3 * PageSize) <
              KernelIOMappings::Base);

llvm::Error decodeAsync(const llvm::json::Object &O, KernelFirmware::Async &A,
                        bool I386) {
  if (auto E = keys(O, {"op", "name", "device", "errno", "bytes_hex", "missing",
                        "uevent", "gfp", "callback", "context", "delivery",
                        "completion", "completion_symbol"}))
    return E;
  auto Callback = text(O, "callback", 512);
  if (!Callback)
    return Callback.takeError();
  A.Callback = std::move(*Callback);
  auto UEvent = O.getBoolean("uevent");
  if (!UEvent)
    return failure("firmware uevent requires a boolean");
  A.UEvent = *UEvent;
  auto GFP = number(O.get("gfp"), "gfp");
  if (!GFP)
    return GFP.takeError();
  if (*GFP > UINT32_MAX)
    return failure("invalid firmware gfp flags");
  A.GFP = uint32_t(*GFP);
  const uint64_t Limit = I386 ? UINT32_MAX : UINT64_MAX;
  if (const auto *Value = O.get("context")) {
    auto Context = number(Value, "context");
    if (!Context)
      return Context.takeError();
    if (*Context > Limit)
      return failure("firmware context exceeds the guest word");
    A.Context = *Context;
  }
  if (O.get("errno")) {
    if (O.get("delivery") || O.get("completion") ||
        O.get("completion_symbol") || O.get("missing") || O.get("bytes_hex"))
      return failure("rejected firmware submission cannot deliver a callback");
    return llvm::Error::success();
  }
  if (O.get("missing") &&
      (O.getBoolean("missing") != true || O.get("bytes_hex")))
    return failure("firmware missing requires true and no payload");
  auto When = O.getString("delivery");
  if (When == "on_wait" && O.get("completion_symbol")) {
    if (O.get("completion"))
      return failure("ambiguous firmware completion");
    auto Symbol = text(O, "completion_symbol", 512);
    if (!Symbol)
      return Symbol.takeError();
    A.CompletionSymbol = std::move(*Symbol);
  } else if (When == "on_wait") {
    const unsigned W = I386 ? 4 : 8;
    if (auto E = positive(O, "completion", A.Completion, Limit - (4 * W - 1)))
      return E;
    if (A.Completion % W)
      return failure("misaligned firmware completion");
  } else if (When != "before_return" || O.get("completion") ||
             O.get("completion_symbol"))
    return failure(
        "firmware delivery requires before_return or on_wait with completion");
  return llvm::Error::success();
}

llvm::Error decodeRequest(const llvm::json::Object &O,
                          KernelFirmware::Request &R, uint64_t &Cursor,
                          uint64_t &Remaining, bool I386) {
  auto Op = O.getString("op");
  if (!Op || !KernelFirmware::isRequest(*Op))
    return failure("unsupported firmware operation");
  R.Function = Op->str();
  if (*Op == "request_firmware_nowait") {
    auto &Work = R.Work.emplace(KernelFirmware::Async{});
    if (auto E = decodeAsync(O, Work, I386))
      return E;
  } else if (auto E = keys(O, {"op", "name", "device", "errno", "bytes_hex",
                               "size", "offset"}))
    return E;
  const bool Partial = *Op == "request_partial_firmware_into_buf";
  const bool Buffered = Partial || *Op == "request_firmware_into_buf";
  if (Buffered != bool(O.get("size")) || Partial != bool(O.get("offset")))
    return failure("firmware size or offset does not match the operation");
  if (Buffered) {
    if (auto E = positive(O, "size", R.Capacity, MaxBytes))
      return E;
    if (Partial) {
      auto Offset = number(O.get("offset"), "offset");
      if (!Offset)
        return Offset.takeError();
      if (*Offset > (I386 ? uint64_t(UINT32_MAX) : UINT64_MAX))
        return failure("firmware offset exceeds the guest word");
      R.Offset = *Offset;
    }
  }
  auto Name = text(O, "name", 4095);
  if (!Name)
    return Name.takeError();
  R.Name = std::move(*Name);
  auto Device = number(O.get("device"), "device");
  if (!Device)
    return Device.takeError();
  if (*Device >= (I386 ? uint64_t(UINT32_MAX) : UINT64_MAX) - 4094)
    return failure("invalid firmware device pointer");
  R.Device = *Device;
  if (R.Work && !R.Device)
    return failure("asynchronous firmware requires a device");
  if (R.Work && O.get("missing"))
    return llvm::Error::success();
  if (O.get("errno")) {
    if (O.get("bytes_hex"))
      return failure("failed firmware requests cannot supply data");
    return positive(O, "errno", R.Error, 4095);
  }
  auto Bytes = O.getString("bytes_hex");
  if (!Bytes || Bytes->empty() || Bytes->size() % 2 ||
      Bytes->size() / 2 > Remaining || !llvm::all_of(*Bytes, llvm::isHexDigit))
    return failure("firmware requires nonempty hex data within 16 MiB");
  const auto Size = Bytes->size() / 2;
  Remaining -= Size;
  const uint64_t Data = llvm::alignTo(Cursor + PageSize, Alignment);
  R.Address = Data - PageSize;
  if (Buffered && Size > R.Capacity)
    return failure("firmware response exceeds the caller's buffer");
  R.Storage.resize(PageSize + (Buffered ? 0 : llvm::alignTo(Size, PageSize)));
  // struct firmware starts with size_t and a data pointer, followed by
  // the loader's private pointer. The latter stays null.
  if (I386) {
    llvm::support::endian::write32le(R.Storage.data(), uint32_t(Size));
    llvm::support::endian::write32le(R.Storage.data() + 4, uint32_t(Data));
  } else {
    llvm::support::endian::write64le(R.Storage.data(), Size);
    llvm::support::endian::write64le(R.Storage.data() + 8, Data);
  }
  auto Payload = llvm::fromHex(*Bytes);
  if (Buffered)
    R.Payload.assign(Payload.begin(), Payload.end());
  else
    llvm::copy(Payload, R.Storage.begin() + PageSize);
  Cursor = R.Address + R.Storage.size() + PageSize;
  return llvm::Error::success();
}
} // namespace

bool KernelFirmware::isRequest(llvm::StringRef Name) {
  return Name == "request_firmware" || Name == "request_firmware_direct" ||
         Name == "firmware_request_nowarn" ||
         Name == "firmware_request_platform" ||
         Name == "request_firmware_into_buf" ||
         Name == "request_partial_firmware_into_buf" ||
         Name == "request_firmware_nowait";
}

llvm::Expected<KernelFirmware> decodeFirmware(const llvm::json::Value &Input,
                                              bool I386) {
  auto *Records = Input.getAsArray();
  if (!Records || Records->empty() || Records->size() > MaxRequests)
    return failure("firmware requires 1 to 256 requests");
  KernelFirmware Result;
  uint64_t Cursor = KernelFirmware::Base, Remaining = MaxBytes;
  for (const auto &Record : *Records) {
    const auto *O = Record.getAsObject();
    if (!O)
      return failure("expected a firmware request object");
    auto &R = Result.Requests.emplace_back();
    if (auto E = decodeRequest(*O, R, Cursor, Remaining, I386))
      return std::move(E);
    Result.Reserved += R.Storage.size();
    Result.Buffered += R.Capacity != 0;
    if (R.Work) {
      ++Result.AsyncRequests;
      Result.UsesWait |=
          R.Work->Completion != 0 || !R.Work->CompletionSymbol.empty();
    }
  }
  return Result;
}

llvm::Error KernelFirmware::publish(ExecutionBackend &CPU, Request &R) {
  // A missing image still runs its continuation, with a null first argument.
  if (!R.Address)
    return llvm::Error::success();
  const InitializedMapping Mapping{R.Address, Read, R.Storage};
  auto Transaction = CPU.addressSpace()->prepareMappings(Mapping);
  if (!Transaction)
    return Transaction.takeError();
  if (auto E = (*Transaction)->commit())
    return E;
  R.Active = true;
  ++Active;
  return llvm::Error::success();
}

llvm::Expected<uint64_t>
KernelServices::submitFirmware(ExecutionBackend &CPU, const IntegerABI &ABI,
                               KernelFirmware::Request &R, uint64_t Module,
                               uint64_t UEvent, uint64_t Name) {
  const auto &A = *R.Work;
  if (Firmware.Pending)
    return failure("firmware callback is already pending");
  if (Module != Firmware.Module || uint8_t(UEvent) != A.UEvent)
    return failure("firmware module or uevent mismatch");

  // device, gfp, context and callback use four stack slots on i386.
  // On x86-64 only the callback is on the stack.
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  uint64_t Extra[4];
  for (unsigned I = 0; I < 4; ++I) {
    auto Value = ABI.readArgument(CPU, (*SP)[0], 3 + I);
    if (!Value)
      return Value.takeError();
    Extra[I] = *Value;
  }
  if (Extra[0] != R.Device || uint32_t(Extra[1]) != A.GFP ||
      (A.Context && Extra[2] != *A.Context) || Extra[3] != A.Entry)
    return failure("firmware device, flags, context or callback mismatch");
  auto Actual = string(CPU, Name, R.Name.size() + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Name)
    return failure("firmware name mismatch");
  if (R.Error) {
    ++Firmware.Rejected;
  } else {
    if (!A.Completion)
      if (auto E = Firmware.publish(CPU, R))
        return std::move(E);
    Firmware.Pending.emplace(KernelFirmware::Delivery{
        size_t(Firmware.Next), A.Entry, R.Address, Extra[2], A.Completion, {}});
  }
  ++Firmware.Next;
  return uint64_t(0) - R.Error;
}

llvm::Expected<uint64_t>
KernelServices::requestFirmware(ExecutionBackend &CPU, const IntegerABI &ABI,
                                llvm::StringRef Function, uint64_t Output,
                                uint64_t Name, uint64_t Device) {
  if (Firmware.Next == Firmware.Requests.size())
    return failure("firmware requests exhausted");
  auto &R = Firmware.Requests[Firmware.Next];
  if (R.Work && Function == R.Function)
    return submitFirmware(CPU, ABI, R, Output, Name, Device);
  if (Function != R.Function || Device != R.Device)
    return failure("firmware operation or device mismatch");
  auto Actual = string(CPU, Name, R.Name.size() + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Name)
    return failure("firmware name mismatch");
  uint64_t Buffer = 0;
  if (R.Capacity) {
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    // After firmware_p, name and device, i386 puts all remaining
    // regparm(3) arguments on the stack.
    auto Arg = [&](unsigned Index) {
      return ABI.readArgument(CPU, (*SP)[0], Index);
    };
    auto Dest = Arg(3);
    if (!Dest)
      return Dest.takeError();
    auto Size = Arg(4);
    if (!Size)
      return Size.takeError();
    Buffer = *Dest;
    if (*Size != R.Capacity || !Buffer ||
        Buffer > ABI.info().wordMax() - (*Size - 1))
      return failure("firmware buffer address or size mismatch");
    if (Function == "request_partial_firmware_into_buf") {
      auto Offset = Arg(5);
      if (!Offset)
        return Offset.takeError();
      if (*Offset != R.Offset)
        return failure("firmware buffer offset mismatch");
    }
    if (Buffer <= Output ? Output - Buffer < *Size
                         : Buffer - Output < ABI.info().WordSize)
      return failure("firmware output overlaps the caller's buffer");
  }
  uint8_t Bytes[8];
  llvm::support::endian::write64le(Bytes, R.Address);
  const llvm::ArrayRef<uint8_t> Pointer(
      Bytes, CPU.architecture() == GuestArchitecture::X86 ? 4 : 8);
  if (R.Error) {
    if (auto E = store(CPU, Output, Pointer))
      return std::move(E);
  } else {
    // A backing patch normally bypasses guest permissions. Check the
    // driver's destination first, then publish both changes atomically.
    const auto Written = Pointer.size() + R.Payload.size();
    if (Written > limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    auto Writable = CPU.canAccess(Output, Pointer.size(), Write);
    if (!Writable)
      return Writable.takeError();
    if (!*Writable)
      return failure("firmware destination is not writable");
    llvm::SmallVector<BackingPatch, 2> Patches{{Output, Pointer}};
    if (R.Capacity) {
      auto Available = CPU.canAccess(Buffer, R.Capacity, Write);
      if (!Available)
        return Available.takeError();
      if (!*Available)
        return failure("firmware buffer is not writable");
      // Only the header is owned by the loader. The caller keeps the
      // destination mapping, including any bytes beyond the response.
      if (Pointer.size() == 4)
        llvm::support::endian::write32le(R.Storage.data() + 4,
                                         uint32_t(Buffer));
      else
        llvm::support::endian::write64le(R.Storage.data() + 8, Buffer);
      Patches.push_back({Buffer, R.Payload});
    }
    const InitializedMapping Mapping{R.Address, Read, R.Storage};
    auto Transaction = CPU.addressSpace()->prepareMappings(Mapping, Patches);
    if (!Transaction)
      return Transaction.takeError();
    if (auto E = (*Transaction)->commit())
      return std::move(E);
    Transferred += Written;
    Firmware.Copied += R.Payload.size();
    R.Active = true;
    ++Firmware.Active;
  }
  ++Firmware.Next;
  return uint64_t(0) - R.Error;
}

llvm::Error KernelFirmware::release(ExecutionBackend &CPU, uint64_t Address) {
  if (!Address)
    return llvm::Error::success();
  for (auto &R : Requests) {
    if (!R.Active || R.Address != Address)
      continue;
    if (auto E = CPU.addressSpace()->unmap(Address, R.Storage.size()))
      return E;
    R.Active = false;
    --Active;
    ++Released;
    return llvm::Error::success();
  }
  return failure("release_firmware requires an active descriptor");
}
} // namespace neverd::emulation::linux_supervisor

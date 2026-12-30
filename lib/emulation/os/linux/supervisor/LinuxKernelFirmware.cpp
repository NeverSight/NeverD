//===- LinuxKernelFirmware.cpp - Synchronous guest firmware ------------===//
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

llvm::Error decodeRequest(const llvm::json::Object &O,
                          KernelFirmware::Request &R, uint64_t &Cursor,
                          uint64_t &Remaining, bool I386) {
  if (auto E = keys(O, {"op", "name", "device", "errno", "bytes_hex"}))
    return E;
  auto Op = O.getString("op");
  if (!Op || !KernelFirmware::isRequest(*Op))
    return failure("unsupported synchronous firmware operation");
  R.Function = Op->str();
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
  R.Storage.resize(PageSize + llvm::alignTo(Size, PageSize));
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
  llvm::copy(Payload, R.Storage.begin() + PageSize);
  Cursor = R.Address + R.Storage.size() + PageSize;
  return llvm::Error::success();
}
} // namespace

bool KernelFirmware::isRequest(llvm::StringRef Name) {
  return Name == "request_firmware" || Name == "request_firmware_direct" ||
         Name == "firmware_request_nowarn" ||
         Name == "firmware_request_platform";
}

llvm::Expected<KernelFirmware> decodeFirmware(const llvm::json::Value &Input,
                                              bool I386) {
  auto *Records = Input.getAsArray();
  if (!Records || Records->empty() || Records->size() > MaxRequests)
    return failure("firmware requires 1 to 256 synchronous requests");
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
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::requestFirmware(ExecutionBackend &CPU, llvm::StringRef Function,
                                uint64_t Output, uint64_t Name,
                                uint64_t Device) {
  if (Firmware.Next == Firmware.Requests.size())
    return failure("firmware requests exhausted");
  auto &R = Firmware.Requests[Firmware.Next];
  if (Function != R.Function || Device != R.Device)
    return failure("firmware operation or device mismatch");
  auto Actual = string(CPU, Name, R.Name.size() + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Name)
    return failure("firmware name mismatch");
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
    if (Pointer.size() >
        limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    auto Writable = CPU.canAccess(Output, Pointer.size(), Write);
    if (!Writable)
      return Writable.takeError();
    if (!*Writable)
      return failure("firmware destination is not writable");
    const InitializedMapping Mapping{R.Address, Read, R.Storage};
    const BackingPatch Result{Output, Pointer};
    auto Transaction = CPU.addressSpace()->prepareMappings(Mapping, Result);
    if (!Transaction)
      return Transaction.takeError();
    if (auto E = (*Transaction)->commit())
      return std::move(E);
    Transferred += Pointer.size();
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

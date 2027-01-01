//===- AndroidArguments.cpp - Bionic LP64 scalar varargs ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "AndroidArguments.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

#include <array>
#include <bit>

namespace neverd::emulation::android_model {
llvm::Error Bionic::ArgumentReader::read(uint64_t Address,
                                         llvm::MutableArrayRef<uint8_t> Bytes) {
  if (Bytes.size() > Remaining)
    return failure(diagnostic::ArgumentInputLimit);
  Remaining -= Bytes.size();
  if (auto E = Model.access(Address, Bytes.size(), Read))
    return E;
  Reads.push_back({Address, static_cast<unsigned>(Bytes.size())});
  return Model.CPU.read(Address, Bytes);
}

llvm::Error Bionic::ArgumentReader::initializeVAList(uint64_t Address) {
  if (Address % 8)
    return failure(diagnostic::ArgumentVAListAlignment);
  if (Model.CPU.architecture() == GuestArchitecture::X64) {
    // SysV AMD64 has a single save area, six GP and eight XMM slots.
    // Normalize the byte cursors to offsets from the end of each bank.
    std::array<uint8_t, 24> Bytes{};
    if (auto E = read(Address, Bytes))
      return E;
    const auto GP = llvm::support::endian::read32le(Bytes.data());
    const auto FP = llvm::support::endian::read32le(Bytes.data() + 4);
    Stack = llvm::support::endian::read64le(Bytes.data() + 8);
    const auto Base = llvm::support::endian::read64le(Bytes.data() + 16);
    if (GP > 48 || GP % 8)
      return failure(diagnostic::ArgumentRegisterOffset);
    GROffset = static_cast<int32_t>(GP) - 48;
    // An unused (or exhausted) save area need not be mapped. Leave invalid
    // tops at zero so the first read from that bank reports a bad save area.
    if (Base <= UINT64_MAX - 48)
      GRTop = Base + 48;
    if (Base <= UINT64_MAX - 176)
      VRTop = Base + 176;
    VROffset = FP >= 48 && FP <= 176 ? static_cast<int32_t>(FP) - 176 : -129;
    HasVAList = StackLoaded = true;
    return llvm::Error::success();
  }
  std::array<uint8_t, 32> Bytes{};
  if (auto E = read(Address, Bytes))
    return E;
  Stack = llvm::support::endian::read64le(Bytes.data());
  GRTop = llvm::support::endian::read64le(Bytes.data() + 8);
  VRTop = llvm::support::endian::read64le(Bytes.data() + 16);
  GROffset =
      static_cast<int32_t>(llvm::support::endian::read32le(Bytes.data() + 24));
  if (GROffset < -64 || GROffset % 8)
    return failure(diagnostic::ArgumentRegisterOffset);
  VROffset = std::bit_cast<int32_t>(
      llvm::support::endian::read32le(Bytes.data() + 28));
  HasVAList = StackLoaded = true;
  // Validate the FP cursor only when it is used. GP-only callers need not
  // supply a valid, otherwise unobserved vector save area.
  return llvm::Error::success();
}

llvm::Expected<uint64_t> Bionic::ArgumentReader::next(unsigned Size) {
  assert((Size == 4 || Size == 8) && "unsupported GP argument width");
  // Narrow scalar arguments are promoted to int. Their other four bytes are
  // unspecified, but both widths consume one eight-byte argument slot.
  const auto Count = Model.CPU.architecture() == GuestArchitecture::X64
                         ? 6u
                         : Call.Arguments.size();
  if (!HasVAList && NextRegister < Count) {
    uint64_t Value = Call.Arguments[NextRegister++];
    return Size == 4 ? static_cast<uint32_t>(Value) : Value;
  }
  uint64_t Address;
  if (HasVAList && GROffset < 0) {
    const uint64_t Offset = -int64_t(GROffset);
    if (GRTop % 8 || GRTop < Offset)
      return failure(diagnostic::ArgumentRegisterSaveArea);
    Address = GRTop - Offset;
    GROffset += 8;
  } else {
    auto Next = stackArgument();
    if (!Next)
      return Next.takeError();
    Address = *Next;
  }
  std::array<uint8_t, 8> Bytes{};
  if (auto E = read(Address, llvm::MutableArrayRef(Bytes).take_front(Size)))
    return std::move(E);
  return llvm::support::endian::read64le(Bytes.data());
}

llvm::Expected<uint64_t> Bionic::ArgumentReader::stackArgument() {
  if (!StackLoaded) {
    const auto ISA = Model.CPU.architecture();
    auto SP = Model.CPU.readRegister(linux_model::serviceABI(ISA).StackPointer);
    if (!SP)
      return SP.takeError();
    Stack = (*SP)[0];
    if (ISA == GuestArchitecture::X64) {
      // Skip the saved return address and any fixed stack arguments.
      const uint64_t Skip =
          8 + (NextRegister > 6 ? 8ULL * (NextRegister - 6) : 0);
      if (Stack > UINT64_MAX - Skip || (Stack + 8) % 16)
        return failure(diagnostic::ArgumentCallStackAlignment);
      Stack += Skip;
    } else if (Stack % 16)
      return failure(diagnostic::ArgumentCallStackAlignment);
    StackLoaded = true;
  }
  if (Stack % 8 || Stack > UINT64_MAX - 8)
    return failure(diagnostic::ArgumentStack);
  const auto Address = Stack;
  Stack += 8;
  return Address;
}

llvm::Expected<uint64_t> Bionic::ArgumentReader::nextFloating() {
  if (!HasVAList && NextVector < 8) {
    const auto ISA = Model.CPU.architecture();
    if (ISA == GuestArchitecture::X64) {
      auto AX = Model.CPU.readRegister(CPURegister::X64AX);
      if (!AX)
        return AX.takeError();
      const auto Count = static_cast<uint8_t>((*AX)[0]);
      if (Count > 8 || NextVector >= Count)
        return failure(diagnostic::ArgumentVectorCount);
    }
    auto Value = Model.CPU.readRegister(vectorRegister(ISA, NextVector++));
    if (!Value)
      return Value.takeError();
    return (*Value)[0];
  }
  if (HasVAList && (VROffset < -128 || VROffset % 16))
    return failure(diagnostic::ArgumentVectorOffset);
  uint64_t Address;
  if (HasVAList && VROffset < 0) {
    const uint64_t Offset = -int64_t(VROffset);
    if (VRTop % 16 || VRTop < Offset)
      return failure(diagnostic::ArgumentRegisterSaveArea);
    Address = VRTop - Offset;
    VROffset += 16;
  } else {
    auto Next = stackArgument();
    if (!Next)
      return Next.takeError();
    Address = *Next;
  }
  std::array<uint8_t, 8> Bytes{};
  if (auto E = read(Address, Bytes))
    return std::move(E);
  return llvm::support::endian::read64le(Bytes.data());
}

bool Bionic::ArgumentReader::overlaps(uint64_t Address, unsigned Size) const {
  for (const auto &Range : Reads)
    if (Address <= Range.Address ? Range.Address - Address < Size
                                 : Address - Range.Address < Range.Size)
      return true;
  return false;
}
} // namespace neverd::emulation::android_model

//===- X86SgxMemory.cpp - Software EPC and EPCM ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Checked guest-state import and enclave accesses after ordinary paging.
//===----------------------------------------------------------------------===//

#include "neverd/translate/X86/X86SgxMemory.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/Errc.h"

#include <bit>

namespace neverd::translate {
namespace {
constexpr uint64_t PageMask = 4095;
llvm::Error invalid(const char *Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, Message);
}
} // namespace

std::vector<X86SgxXSaveComponent> X86SgxFeatures::xsaveComponents() const {
  std::vector<X86SgxXSaveComponent> Result;
  const std::pair<unsigned, uint32_t> Sizes[] = {
      {3, 64},   {4, 64},  {5, 64},    {6, 512},
      {7, 1024}, {17, 64}, {18, 8192}, {19, 128}};
  for (auto [Bit, Size] : Sizes)
    if (auto I = XSaveOffsets.find(Bit); I != XSaveOffsets.end())
      Result.push_back({Bit, I->second, Size});
  if (PKRUOffset)
    Result.push_back({9, *PKRUOffset, 8});
  return Result;
}

bool X86SgxFeatures::validXFRM(uint64_t Mask) {
  for (uint64_t Group : {MPX, AVX512, AMX})
    if ((Mask & Group) && (Mask & Group) != Group)
      return false;
  return (Mask & 3) == 3 && (!(Mask & AVX512) || (Mask & 4));
}

uint64_t X86SgxFeatures::boundXFRM() const {
  uint64_t Mask = 7;
  for (const auto &C : xsaveComponents())
    Mask |= C.mask();
  return Mask;
}

uint64_t X86SgxFeatures::xsaveExtent(uint64_t Mask) const {
  uint64_t End = Mask & 4 ? 832 : 576;
  for (const auto &C : xsaveComponents())
    if (Mask & C.mask())
      End = std::max(End, uint64_t(C.Offset) + C.Size);
  return End;
}

llvm::Expected<std::unique_ptr<X86SgxMemory>>
X86SgxMemory::create(std::vector<X86SgxPage> Pages,
                     std::optional<X86SgxEnclave> Active) {
  return create(std::move(Pages), Active, {});
}

llvm::Expected<std::unique_ptr<X86SgxMemory>>
X86SgxMemory::create(std::vector<X86SgxPage> Pages,
                     std::optional<X86SgxEnclave> Active,
                     X86SgxFeatures Features) {
  if (Features.Report2Write &&
      (!Features.SGX256 ||
       (*Features.Report2Write != X86SgxReport2Write::Payload768 &&
        *Features.Report2Write != X86SgxReport2Write::ZeroReservedTail)))
    return invalid(
        "REPORT2 write footprint requires a supported 256BITSGX profile");
  const auto Coverage = Features.Report2MACCoverage;
  if (Coverage && (!Features.SGX256 ||
                   (Coverage != X86SgxReport2MACCoverage::Operation192 &&
                    Coverage != X86SgxReport2MACCoverage::Verifiable224)))
    return invalid("invalid EREPORT2 MAC coverage for this processor");
  const auto Verification = Features.VerifyReport2;
  if (Verification && Verification != X86SgxVerifyReport2Profile::Unbound &&
      Verification != X86SgxVerifyReport2Profile::SDM093 &&
      Verification != X86SgxVerifyReport2Profile::TDX002)
    return invalid("invalid EVERIFYREPORT2 processor profile");
  const auto Flags = Features.VerifyReport2Flags;
  if (Flags &&
      (!Verification || (Flags != X86SgxVerifyReport2Flags::SetStatus &&
                         Flags != X86SgxVerifyReport2Flags::Preserve)))
    return invalid("invalid EVERIFYREPORT2 status-flag binding");
  if (Features.MaxEnclaveSize64 &&
      (*Features.MaxEnclaveSize64 < 13 || *Features.MaxEnclaveSize64 >= 64))
    return invalid(
        "SGX max enclave size must be a representable CPUID exponent");
  auto Memory = std::make_unique<X86SgxMemory>();
  if ((!Features.SHA384Measurements &&
       (Features.SHA384Extend128 || Features.SHA384SignatureHash48 ||
        Features.LaunchKeyHashHigh)) ||
      (Features.LaunchToken256 && !Features.SGX256) ||
      (Features.MeasureLegacyBitmap && !Features.IndirectBranchTracking))
    return invalid(
        "SGX build profile exceeds the processor's enumerated features");
  auto Components = Features.xsaveComponents();
  if (Components.size() !=
      Features.XSaveOffsets.size() + unsigned(Features.PKRUOffset.has_value()))
    return invalid("unsupported standard-format XSAVE component");
  llvm::sort(Components,
             [](const auto &A, const auto &B) { return A.Offset < B.Offset; });
  uint64_t End = Features.SupportedXFRM & 4 ? 832 : 576;
  for (const auto &C : Components) {
    if (C.Offset < End || !(Features.SupportedXFRM & C.mask()) ||
        (C.Bit == 9 && (C.Offset & 7)))
      return invalid("overlapping or unenumerated standard XSAVE component");
    End = uint64_t(C.Offset) + C.Size;
    if (End > UINT32_MAX)
      return invalid("standard XSAVE extent exceeds the CPUID size field");
    if (C.Bit != 6 && C.Bit != 7 && C.Bit != 9)
      Memory->ExtendedRegisters[C.Bit].resize(C.Size);
  }
  Memory->Features = Features;
  for (auto &Page : Pages) {
    if ((Page.Physical | Page.Linear | Page.OwnerSECS) & PageMask ||
        Page.Type > X86SgxPageType::ShadowRest ||
        uint8_t(Page.Permissions) > 7 ||
        (x86SgxShadowPage(Page.Type) &&
         (!Features.cetMask() ||
          Page.Permissions !=
              (MemoryPermission::Read | MemoryPermission::Write))) ||
        (Page.Type != X86SgxPageType::Regular && !x86SgxShadowPage(Page.Type) &&
         Page.Permissions != MemoryPermission::None) ||
        (hasPermission(Page.Permissions, MemoryPermission::Write) &&
         !hasPermission(Page.Permissions, MemoryPermission::Read)))
      return invalid("invalid software EPCM page");
    if (Page.EnclaveID)
      return invalid("a fresh EPC import starts a new private paging domain");
    if (Page.Valid && Page.Type == X86SgxPageType::SECS)
      Page.EnclaveID = Memory->Package->NextEnclaveID++;
    if (!Memory->Package->Pages.emplace(Page.Physical, std::move(Page)).second)
      return invalid("duplicate software EPC physical page");
  }
  if (auto E = Memory->bindActive(Active))
    return std::move(E);
  return Memory;
}

llvm::Error X86SgxMemory::bindX87(std::array<uint8_t, 160> Image,
                                  uint64_t Value) {
  if (Running || !X86SgxFeatures::validXFRM(Value) ||
      (Value & ~Features.boundXFRM()))
    return invalid(
        "software SGX requires an idle CPU and a bound layout for XCR0");
  X87 = Image;
  OutsideXCR0 = Value;
  ++Generation;
  return llvm::Error::success();
}

llvm::ArrayRef<uint8_t> X86SgxMemory::xstateComponent(unsigned Bit) const {
  auto I = ExtendedRegisters.find(Bit);
  return I == ExtendedRegisters.end() ? llvm::ArrayRef<uint8_t>()
                                      : llvm::ArrayRef(I->second);
}

bool X86SgxMemory::validXStateImage(unsigned Bit,
                                    llvm::ArrayRef<uint8_t> Image) {
  if (Bit != 17 || Image[0] == 0)
    return true;
  if (Image[0] != 1)
    return false;
  auto Zero = [](llvm::ArrayRef<uint8_t> Bytes) {
    return llvm::all_of(Bytes, [](uint8_t B) { return B == 0; });
  };
  if (!Zero(Image.slice(2, 14)) || !Zero(Image.slice(32, 16)) ||
      !Zero(Image.slice(56)))
    return false;
  for (unsigned T = 0; T != 8; ++T) {
    const auto Cols =
        llvm::support::endian::read16le(Image.data() + 16 + T * 2);
    const auto Rows = Image[48 + T];
    if (Cols > 64 || Rows > 16 || bool(Cols) != bool(Rows))
      return false;
  }
  return true;
}

llvm::Error X86SgxMemory::bindXStateComponent(unsigned Bit,
                                              llvm::ArrayRef<uint8_t> Image) {
  auto I = ExtendedRegisters.find(Bit);
  if (I == ExtendedRegisters.end() || I->second.size() != Image.size() ||
      !(xcr0() & (uint64_t{1} << Bit)) || !validXStateImage(Bit, Image))
    return invalid("invalid or disabled extended register component");
  llvm::copy(Image, I->second.begin());
  if (Bit == 4)
    std::fill(I->second.begin() + 16, I->second.end(), 0);
  if (Bit == 17 && !Image[0])
    llvm::fill(I->second, 0);
  ++Generation;
  return llvm::Error::success();
}

std::optional<std::array<uint8_t, 32>>
X86SgxMemory::buildingMeasurement(uint64_t SECS) const {
  auto Bytes = buildingMeasurementBytes(SECS);
  if (!Bytes || Bytes->size() != 32)
    return {};
  std::array<uint8_t, 32> Digest;
  llvm::copy(*Bytes, Digest.begin());
  return Digest;
}

std::optional<std::vector<uint8_t>>
X86SgxMemory::buildingMeasurementBytes(uint64_t SECS) const {
  auto It = Package->Measurements.find(SECS);
  if (It == Package->Measurements.end())
    return {};
  return It->second.result();
}

X86SgxMemory::BuildHash::BuildHash(bool Wide) {
  if (Wide)
    Hash.emplace<SHA512>(/*Use384=*/true);
}

void X86SgxMemory::BuildHash::update(llvm::ArrayRef<uint8_t> Bytes) {
  if (auto *Narrow = std::get_if<llvm::SHA256>(&Hash))
    Narrow->update(Bytes);
  else
    std::get<SHA512>(Hash).update(
        {reinterpret_cast<const char *>(Bytes.data()), Bytes.size()});
}

void X86SgxMemory::BuildHash::updateHeader(
    const std::array<uint8_t, 64> &Block) {
  update(Block);
  if (wide()) {
    static constexpr std::array<uint8_t, 64> Padding{};
    update(Padding);
  }
}

std::vector<uint8_t> X86SgxMemory::BuildHash::result() const {
  if (const auto *Narrow = std::get_if<llvm::SHA256>(&Hash)) {
    auto Copy = *Narrow;
    auto Digest = Copy.final();
    return {Digest.begin(), Digest.end()};
  }
  auto Digest = std::get<SHA512>(Hash).result();
  return {Digest.begin(), Digest.end()};
}

llvm::Error X86SgxMemory::bindCET(X86SgxCETState State) {
  return bindCET(State, SystemCET);
}

llvm::Error X86SgxMemory::bindCET(X86SgxCETState State,
                                  X86SystemCETState System) {
  const uint64_t Tracker = X86SgxCETState::Tracker | X86SgxCETState::Suppress;
  const auto Allowed =
      Features.cetMask() |
      (Features.IndirectBranchTracking ? (Tracker | ~uint64_t{4095}) : 0);
  const auto Invalid = [&](uint64_t Control) {
    return (Control & ~Allowed) || (Control & Tracker) == Tracker;
  };
  if (Running || !Features.cetMask() || Invalid(State.UserCET) ||
      Invalid(System.SupervisorCET) || (System.InterruptSSPTable & 7) ||
      llvm::any_of(System.PrivilegeSSP, [](uint64_t P) { return P & 3; }) ||
      (!Features.ShadowStack &&
       (State.SSP || System.InterruptSSPTable ||
        llvm::any_of(System.PrivilegeSSP, [](uint64_t P) { return P != 0; }))))
    return invalid("invalid or active software CET bank");
  CET = State;
  SystemCET = System;
  ++Generation;
  return llvm::Error::success();
}

void X86SgxMemory::bindKeyPlatform(
    std::shared_ptr<const X86SgxKeyPlatform> Platform) {
  if (Package->Keys != Platform) {
    Package->Keys = std::move(Platform);
    ++Package->Generation;
  }
}

llvm::Error X86SgxMemory::bindPageTracking(uint64_t Physical,
                                           uint64_t OwnerSECS, bool Complete) {
  auto I = Package->Pages.find(Physical);
  if (!Features.SGX2 || I == Package->Pages.end() || !I->second.Valid ||
      I->second.OwnerSECS != OwnerSECS ||
      !(I->second.PermissionRestricted || I->second.Modified))
    return invalid("tracking requires the current modified or restricted EPC "
                   "page and its SECS");
  if (Package->PageEpochs.contains(Physical)) {
    if (trackingComplete(I->second) != Complete)
      return invalid("tracking observation disagrees with the EPC entry epoch");
    return llvm::Error::success();
  }
  if (I->second.TrackingComplete != Complete) {
    I->second.TrackingComplete = Complete;
    ++Package->Generation;
  }
  return llvm::Error::success();
}

void X86SgxMemory::disableAfterMachineCheck() {
  if (Enabled) {
    Enabled = false;
    ++Generation;
  }
}

llvm::Error X86SgxMemory::bindActive(std::optional<X86SgxEnclave> Enclave) {
  if (Running)
    return invalid("use EEXIT or AEX to leave a running enclave thread");
  if (Enclave) {
    if (!Enabled)
      return invalid("machine check disabled the enclave processor");
    const auto I = Package->Pages.find(Enclave->SECS);
    if (!std::has_single_bit(Enclave->Size) || Enclave->Size <= PageMask ||
        (Enclave->Base & (Enclave->Size - 1)) || I == Package->Pages.end() ||
        I->second.Type != X86SgxPageType::SECS || !I->second.Valid ||
        I->second.Blocked)
      return invalid(
          "active enclave requires a valid SECS and aligned ELRANGE");
  }
  setActive(Enclave);
  ++Generation;
  return llvm::Error::success();
}

llvm::Error
X86SgxMemory::validateBacking(const GuestState &RAM,
                              const X86PagingFeatures &Features) const {
  if (!Package->Pages.empty() &&
      Package->Pages.rbegin()->first >> Features.PhysicalAddressBits)
    return invalid("EPC page exceeds MAXPHYADDR");
  for (const auto &Region : RAM.Memory) {
    if (Region.Bytes.empty())
      continue;
    const auto First = Package->Pages.lower_bound(Region.Address & ~PageMask);
    if (First != Package->Pages.end() &&
        First->first <= Region.Address + (Region.Bytes.size() - 1))
      return invalid("ordinary physical RAM overlaps a private EPC page");
  }
  return llvm::Error::success();
}

X86SgxMemory::Access X86SgxMemory::resolve(const X86LinearAccess &A,
                                           const X86PagingState &Controls,
                                           uint64_t Physical) {
  const auto I = Package->Pages.find(Physical & ~PageMask);
  const bool Direct = Active && !A.ImplicitSupervisor && A.CPL == 3 &&
                      Active->contains(A.Address);
  if (!Direct)
    return {I == Package->Pages.end() ? Target::RAM : Target::AbortPage};
  const bool Write = A.Kind == MemoryAccessKind::Write,
             Fetch = A.Kind == MemoryAccessKind::Execute;
  const auto Required = Write   ? MemoryPermission::Write
                        : Fetch ? MemoryPermission::Execute
                                : MemoryPermission::Read;
  if (I != Package->Pages.end()) {
    auto &P = I->second;
    if (P.Valid && !P.Blocked && !P.Pending && !P.Modified &&
        ((P.Type == X86SgxPageType::Regular && !A.ShadowStack) ||
         (x86SgxShadowPage(P.Type) && !Fetch && (!Write || A.ShadowStack))) &&
        P.OwnerSECS == Active->SECS && P.Linear == (A.Address & ~PageMask) &&
        hasPermission(P.Permissions, Required))
      return {Target::Private, P.Bytes.data() + (Physical & PageMask)};
  }
  return {Target::RAM, nullptr, x86PageFault(0x8001, Controls, A)};
}

} // namespace neverd::translate

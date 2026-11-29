//===- X86SgxSupervisor.cpp - SGX supervisor leaf functions ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// x64 ENCLS in a serialized EPC. Explicit operands undergo ordinary paging
/// before the instruction can change a private page or its measurement.
//===----------------------------------------------------------------------===//

#include "X86ModeState.h"
#include "X86SgxExecution.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>

namespace neverd::analysis::detail {
using namespace translate;
namespace {
namespace le = llvm::support::endian;
constexpr unsigned PageSize = X86SgxPage::Size;
enum class Leaf : uint32_t {
  Create,
  Add,
  Init,
  Remove,
  DebugRead,
  DebugWrite,
  Extend,
  LoadBlocked,
  Load,
  Block,
  AllocateVA,
  WriteBack,
  Track,
  Augment,
  Restrict,
  ModifyType
};
constexpr uint32_t Carry = 1, Zero = 0x40, ArithmeticFlags = 0x8d5;

bool zero(llvm::ArrayRef<uint8_t> Bytes) {
  return llvm::all_of(Bytes, [](uint8_t B) { return B == 0; });
}

void measure(auto &Hash, llvm::StringRef Tag, uint64_t Offset,
             llvm::ArrayRef<uint8_t> Fields = {}) {
  std::array<uint8_t, 64> Block{};
  llvm::copy(Tag, Block.begin());
  le::write64le(Block.data() + 8, Offset);
  llvm::copy(Fields, Block.begin() + 16);
  Hash.updateHeader(Block);
}

bool validSecs(llvm::ArrayRef<uint8_t> Source, const X86SgxFeatures &Features,
               const X86PagingState &Controls) {
  const uint8_t *B = Source.data();
  const uint64_t Size = le::read64le(B), Base = le::read64le(B + 8);
  const uint64_t Attr = le::read64le(B + 48), XFRM = le::read64le(B + 56);
  const auto Bitmap = le::read64le(B + 24);
  const bool ValidCET =
      !(B[32] & ~Features.cetMask()) &&
      (!(Bitmap || B[32]) || (Attr & X86SgxFeatures::CET)) &&
      (!Bitmap ||
       (Features.IndirectBranchTracking && !(Bitmap & (PageSize - 1)) &&
        llvm::isIntN(Controls.CR4 & 0x1000 ? 57 : 48, int64_t(Base + Bitmap))));
  return ValidCET && Size >= 2 * PageSize && std::has_single_bit(Size) &&
         !(Base & (Size - 1)) &&
         llvm::isIntN(Controls.CR4 & 0x1000 ? 57 : 48, int64_t(Base)) &&
         Size < (uint64_t{1} << *Features.MaxEnclaveSize64) &&
         le::read32le(B + 16) &&
         Features.xsaveExtent(XFRM) + 184 + (le::read32le(B + 20) ? 16 : 0) <=
             uint64_t(le::read32le(B + 16)) * PageSize &&
         !(le::read32le(B + 20) & ~Features.miscMask()) &&
         !(Attr & ~Features.allowedAttributes()) && (Attr & 4) &&
         X86SgxFeatures::validXFRM(XFRM) && !(XFRM & ~Features.SupportedXFRM) &&
         zero(Source.slice(33, 15)) && zero(Source.slice(96, 32)) &&
         zero(Source.slice(160, 32)) && zero(Source.drop_front(262)) &&
         ((Attr & X86SgxFeatures::KSS) ||
          (zero(Source.slice(192, 64)) && !le::read16le(B + 260)));
}
} // namespace

llvm::Expected<bool>
X86SgxExecution::readSupervisor(X86PagedMemory &M, X86ModeExecutionResult &Out,
                                uint64_t Address, unsigned Size,
                                std::vector<uint8_t> &Saved) {
  if (!Saved.empty())
    return true;
  std::vector<uint8_t> Buffer(Size);
  auto Result = M.load({Address, MemoryAccessKind::Read, 0}, Buffer);
  if (!Result)
    return Result.takeError();
  Out.SelfModifications.insert(Out.SelfModifications.end(),
                               Result->SelfModifications.begin(),
                               Result->SelfModifications.end());
  Out.Exception = Result->Exception;
  Out.BackingFault = Result->BackingFault;
  if (Out.BackingFault)
    Out.Status = X86LegacyExecutionStatus::BackingFault;
  if (Out.Exception || Out.BackingFault)
    return false;
  Saved = std::move(Buffer);
  return true;
}

llvm::Expected<bool> X86SgxExecution::resolveSupervisor(
    X86PagedMemory &M, X86ModeExecutionResult &Out, uint64_t Address,
    MemoryAccessKind Kind, std::optional<uint64_t> &Physical) {
  if (Physical)
    return true;
  uint64_t PA;
  auto Ready = walkOperand(M, {Address, Kind, 0}, Out, PA);
  if (!Ready || !*Ready)
    return Ready;
  if (!M.sgxMemory()->Package->Pages.contains(
          llvm::alignDown(PA, uint64_t(PageSize)))) {
    Out.Exception = x86PageFault(0x8001, M.controls(), {Address, Kind, 0});
    return false;
  }
  Physical = PA;
  return true;
}

llvm::Expected<X86ModeExecutionResult> X86SgxExecution::supervisor(
    X86ModeState &S, X86PagedMemory &M, llvm::ArrayRef<uint8_t> Bytes,
    bool Fetched, bool Undefined, X86SgxInstructionProgress &Progress,
    X86EventKind &FaultKind, const std::function<bool()> &LaunchEvent) {
  X86ModeExecutionResult Out;
  auto &EPC = *M.sgxMemory();
  auto &R = modeRegisters(S);
  auto Fault = [&](unsigned Vector) {
    Out.Exception = X86MemoryException{uint8_t(Vector), 0, {}};
    return Out;
  };
  const auto Unbound = [&](const char *Reason) {
    Out.Status = X86LegacyExecutionStatus::ModeUnavailable;
    Out.OwnerError = Reason;
    return Out;
  };
  if ((R.RFlags & 0x100) && !S.Debug)
    return Unbound("single-stepping ENCLS requires the debug bank");
  if (!Fetched) {
    auto Ready = fetchX86SystemInstruction(S, M, Bytes, {}, Out, FaultKind);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready)
      return Out;
  }
  if (Undefined || !EPC.enabled() || !(M.controls().CR0 & 1) ||
      (R.RFlags & 0x20000) || (S.Core.Core.Core.CS.Selector & 3) ||
      (S.SMM && S.SMM->Active))
    return Fault(6);
  if (!(M.controls().CR0 & 0x80000000))
    return Fault(13);
  const auto Op = Leaf(uint32_t(R.GPR[0]));
  switch (Op) {
  case Leaf::Augment:
  case Leaf::Restrict:
  case Leaf::ModifyType:
    if (!EPC.Features.SGX2)
      return Fault(13);
    break;
  case Leaf::WriteBack:
  case Leaf::Load:
  case Leaf::LoadBlocked:
  case Leaf::Init:
  case Leaf::Create:
  case Leaf::Add:
  case Leaf::Remove:
  case Leaf::Extend:
  case Leaf::Block:
  case Leaf::AllocateVA:
  case Leaf::Track:
    break;
  default:
    if (uint32_t(Op) <= 12 || (EPC.Features.SGX2 && uint32_t(Op) <= 15) ||
        uint32_t(Op) == 0x18)
      return Unbound("ENCLS leaf requires an additional platform operation");
    return Fault(13);
  }

  const uint64_t BX = R.GPR[3], CX = R.GPR[1];
  const bool PageIO =
      Op == Leaf::WriteBack || Op == Leaf::Load || Op == Leaf::LoadBlocked;
  const bool Build = Op == Leaf::Create || Op == Leaf::Add;
  if ((Op == Leaf::Init && ((BX & (PageSize - 1)) || (R.GPR[2] & 511))) ||
      ((Build || PageIO || Op == Leaf::Augment) && (BX & 31)) ||
      ((Op == Leaf::Restrict || Op == Leaf::ModifyType) && (BX & 63)) ||
      (Op == Leaf::AllocateVA && BX != 3) ||
      (Op == Leaf::Extend && (BX & (PageSize - 1))))
    return Fault(13);
  const auto PF = [&](uint64_t Address, MemoryAccessKind Kind) {
    Out.Exception = x86PageFault(0x8001, M.controls(), {Address, Kind, 0});
  };
  if (Op == Leaf::Extend) {
    auto Ready =
        resolveSupervisor(M, Out, BX, MemoryAccessKind::Write, Progress.Source);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready)
      return Out;
  }
  if (CX & (Op == Leaf::Extend ? 255 : PageSize - 1))
    return Fault(13);
  const auto Kind =
      Op == Leaf::Extend ? MemoryAccessKind::Read : MemoryAccessKind::Write;
  auto Ready = resolveSupervisor(M, Out, CX, Kind, Progress.Destination);
  if (!Ready)
    return Ready.takeError();
  if (!*Ready)
    return Out;
  auto &P = EPC.Package->Pages.at(
      llvm::alignDown(*Progress.Destination, uint64_t(PageSize)));
  const auto Status = [&](uint32_t Code, uint32_t Flag = 0) {
    R.GPR[0] = Code;
    R.RFlags = (R.RFlags & ~uint64_t(ArithmeticFlags)) | Flag;
  };
  if (PageIO)
    return pageIO(S, M, P, Progress, Bytes.size(), std::move(Out));
  if (Op == Leaf::Init)
    return initialize(S, M, P, Progress, Bytes.size(), std::move(Out),
                      LaunchEvent);
  if (Op == Leaf::Augment || Op == Leaf::Restrict || Op == Leaf::ModifyType)
    return modifySupervisor(S, M, P, Progress, Bytes.size(), std::move(Out));
  if (Build) {
    auto Got = readSupervisor(M, Out, BX, 32, Progress.PageInfo);
    if (!Got)
      return Got.takeError();
    if (!*Got)
      return Out;
    const auto *Info = Progress.PageInfo.data();
    const uint64_t Linear = le::read64le(Info), Src = le::read64le(Info + 8),
                   SI = le::read64le(Info + 16), Root = le::read64le(Info + 24);
    if (((Src | Root | Linear) & (PageSize - 1)) || (SI & 63) ||
        (Op == Leaf::Create && (Root || Linear)))
      return Fault(13);
    if (Op == Leaf::Add) {
      auto Resolved = resolveSupervisor(M, Out, Root, MemoryAccessKind::Read,
                                        Progress.Source);
      if (!Resolved)
        return Resolved.takeError();
      if (!*Resolved)
        return Out;
    }
    Got = readSupervisor(M, Out, SI, 64, Progress.SecurityInfo);
    if (!Got)
      return Got.takeError();
    if (!*Got)
      return Out;
    const auto Flags = le::read64le(Progress.SecurityInfo.data());
    const auto Type = Flags >> 8;
    if (!zero(llvm::ArrayRef(Progress.SecurityInfo).drop_front(8)) ||
        (Flags & ~uint64_t{0xff07}) ||
        (Op == Leaf::Create
             ? Type != 0
             : Type != 1 && Type != 2 &&
                   !(EPC.Features.cetMask() && (Type == 5 || Type == 6))))
      return Fault(13);
    if ((Type == 5 || Type == 6) && !(M.controls().CR4 & (1u << 23)))
      return Fault(13);
    if (P.Valid) {
      PF(CX, Kind);
      return Out;
    }
    if (Op == Leaf::Add) {
      const auto &Owner = EPC.Package->Pages.at(*Progress.Source);
      if (!Owner.Valid || Owner.Type != X86SgxPageType::SECS) {
        PF(Root, MemoryAccessKind::Read);
        return Out;
      }
    }
    Got = readSupervisor(M, Out, Src, PageSize, Progress.Request);
    if (!Got)
      return Got.takeError();
    if (!*Got)
      return Out;
    X86SgxPage New{.Physical = P.Physical};
    llvm::copy(Progress.Request, New.Bytes.begin());
    if (Op == Leaf::Create) {
      if (!EPC.Features.MaxEnclaveSize64)
        return Unbound("ECREATE requires CPUID.12H maximum enclave size");
      if (!(le::read64le(New.Bytes.data() + 48) & 4))
        return Unbound("ECREATE requires the maximum size and SECS rules for a "
                       "non-64-bit enclave");
      if (le::read64le(New.Bytes.data() + 56) & EPC.Features.SupportedXFRM &
          ~EPC.Features.boundXFRM())
        return Unbound(
            "ECREATE requires the selected extended-state SSA geometry");
      if (!validSecs(New.Bytes, EPC.Features, M.controls()))
        return Fault(13);
      const bool Wide =
          le::read64le(New.Bytes.data() + 48) & X86SgxFeatures::SHA384;
      const uint64_t Bitmap = le::read64le(New.Bytes.data() + 24);
      if (Bitmap && !EPC.Features.MeasureLegacyBitmap.has_value())
        return Unbound("ECREATE requires the processor's legacy-bitmap "
                       "measurement layout");
      if (!EPC.Package->NextEnclaveID)
        return Unbound("software EPC exhausted its enclave identifier domain");
      New.EnclaveID = EPC.Package->NextEnclaveID++;
      New.Type = X86SgxPageType::SECS;
      New.Bytes[48] &= ~uint8_t{1};
      std::fill_n(New.Bytes.begin() + 64, 32, 0);
      std::fill_n(New.Bytes.begin() + 256, 4, 0);
      std::array<uint8_t, 64> Block{};
      std::copy_n("ECREATE", 7, Block.begin());
      std::copy_n(New.Bytes.begin() + 16, 4, Block.begin() + 8);
      std::copy_n(New.Bytes.begin(), 8, Block.begin() + 12);
      if (EPC.Features.MeasureLegacyBitmap.value_or(false))
        le::write64le(Block.data() + 20, Bitmap);
      auto Hash = EPC.Package->Measurements.try_emplace(P.Physical, Wide).first;
      Hash->second.updateHeader(Block);
    } else {
      auto &Owner = EPC.Package->Pages.at(*Progress.Source);
      if (le::read64le(Owner.Bytes.data() + 48) & 1)
        return Fault(13);
      auto It = EPC.Package->Measurements.find(Owner.Physical);
      if (It == EPC.Package->Measurements.end())
        return Unbound(
            "EADD requires the uninitialized SECS measurement state");
      const uint64_t Base = le::read64le(Owner.Bytes.data() + 8);
      if (Linear - Base >= le::read64le(Owner.Bytes.data()))
        return Fault(13);
      New.OwnerSECS = Owner.Physical;
      New.Linear = Linear;
      if (Type == 1) {
        if (!zero(llvm::ArrayRef(New.Bytes).drop_front(
                EPC.Features.cetMask() ? 80 : 72)) ||
            (le::read64le(New.Bytes.data() + 8) &
             ~(EPC.Features.AEXNotify ? uint64_t{3} : uint64_t{1})))
          return Fault(13);
        New.Type = X86SgxPageType::TCS;
        le::write64le(New.Bytes.data(), 0);
        New.Bytes[8] &= ~uint8_t{1};
        le::write32le(New.Bytes.data() + 24, 0);
        le::write64le(New.Bytes.data() + 40, 0);
        Progress.SecurityInfo[0] = 0;
      } else if (Type == 5 || Type == 6) {
        const auto Token = le::read64le(New.Bytes.data() + PageSize - 8);
        if (Linear == Base ||
            Linear - Base == le::read64le(Owner.Bytes.data()) - PageSize ||
            (Flags & 7) != 3 || !zero(llvm::ArrayRef(New.Bytes).drop_back(8)) ||
            Token != (Type == 5 ? ((Linear + PageSize) | 1) : 0))
          return Fault(13);
        New.Type = Type == 5 ? X86SgxPageType::ShadowFirst
                             : X86SgxPageType::ShadowRest;
        New.Permissions = MemoryPermission::Read | MemoryPermission::Write;
      } else {
        if ((Flags & 3) == 2)
          return Fault(13);
        New.Permissions = MemoryPermission(Flags & 7);
      }
      measure(It->second, "EADD", Linear - Base,
              llvm::ArrayRef(Progress.SecurityInfo).take_front(48));
    }
    P = std::move(New);
    ++EPC.Package->Generation;
  } else if (Op == Leaf::Extend) {
    if (!P.Valid ||
        (P.Type != X86SgxPageType::Regular && P.Type != X86SgxPageType::TCS &&
         !x86SgxShadowPage(P.Type))) {
      PF(CX, Kind);
      return Out;
    }
    if (P.OwnerSECS != Progress.Source)
      return Fault(13);
    auto &Owner = EPC.Package->Pages.at(*Progress.Source);
    if (le::read64le(Owner.Bytes.data() + 48) & 1)
      return Fault(13);
    auto It = EPC.Package->Measurements.find(Owner.Physical);
    if (It == EPC.Package->Measurements.end())
      return Unbound(
          "EEXTEND requires the uninitialized SECS measurement state");
    if (It->second.wide() && !EPC.Features.SHA384Extend128)
      return Unbound(
          "EEXTEND requires the CPU's SHA-384 header and length binding");
    const unsigned Offset = CX & (PageSize - 1);
    measure(It->second, "EEXTEND",
            P.Linear - le::read64le(Owner.Bytes.data() + 8) + Offset);
    It->second.update(llvm::ArrayRef(P.Bytes).slice(Offset, 256));
    ++EPC.Package->Generation;
  } else if (Op == Leaf::AllocateVA) {
    if (P.Valid) {
      PF(CX, Kind);
      return Out;
    }
    P = {.Physical = P.Physical, .Type = X86SgxPageType::VersionArray};
    ++EPC.Package->Generation;
  } else if (Op == Leaf::Block) {
    if (!P.Valid)
      Status(6, Zero);
    else if (P.Type == X86SgxPageType::SECS)
      Status(18, Carry);
    else if (P.Type == X86SgxPageType::VersionArray)
      Status(5, Carry);
    else if (P.Blocked)
      Status(3, Carry);
    else {
      P.Blocked = true;
      EPC.requireTracking(P);
      ++EPC.Package->Generation;
      Status(0);
    }
  } else if (Op == Leaf::Track) {
    if (!P.Valid || P.Type != X86SgxPageType::SECS) {
      PF(CX, Kind);
      return Out;
    }
    if (EPC.startTracking(P.Physical))
      Status(0);
    else
      Status(17, Zero);
  } else {
    uint32_t Error = 0;
    if (P.Valid) {
      if (P.Type == X86SgxPageType::SECS) {
        if (llvm::any_of(EPC.Package->Pages, [&](const auto &Entry) {
              const auto &Child = Entry.second;
              return Child.Valid && Child.Type != X86SgxPageType::SECS &&
                     Child.Type != X86SgxPageType::VersionArray &&
                     Child.OwnerSECS == P.Physical;
            }))
          Error = 13;
      } else if (P.Type != X86SgxPageType::VersionArray &&
                 !(P.Type == X86SgxPageType::Trimmed && !P.Modified) &&
                 EPC.hasActiveProcessor(P.OwnerSECS))
        Error = 14;
      if (!Error) {
        EPC.Package->PageEpochs.erase(P.Physical);
        if (P.Type == X86SgxPageType::SECS)
          EPC.Package->Epochs.erase(P.Physical);
        EPC.Package->Measurements.erase(P.Physical);
        P.Valid = false;
        ++EPC.Package->Generation;
      }
    }
    Status(Error, Error ? Zero : 0);
  }
  retireEnclaveLeaf(S, Bytes.size(), Out);
  return Out;
}
} // namespace neverd::analysis::detail

//===- X86SgxPaging.cpp - Software EPC paging -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// EWB, ELDB and ELDU share the same authenticated page metadata and VA slot.
//===----------------------------------------------------------------------===//

#include "X86ModeState.h"
#include "X86SgxExecution.h"
#include "X86SgxPagingCipher.h"

#include "llvm/Support/Endian.h"

namespace neverd::analysis::detail {
using namespace translate;
namespace {
namespace le = llvm::support::endian;
using Cipher = X86SgxPagingCipher;
constexpr auto PageSize = X86SgxPage::Size;
constexpr unsigned PageMask = PageSize - 1;
constexpr uint8_t SECS = 0, TCS = 1, Reg = 2, VA = 3, Trim = 4;
uint8_t wireType(X86SgxPageType T) {
  switch (T) {
  case X86SgxPageType::Regular:
    return Reg;
  case X86SgxPageType::TCS:
    return TCS;
  case X86SgxPageType::SECS:
    return SECS;
  case X86SgxPageType::VersionArray:
    return VA;
  case X86SgxPageType::ShadowFirst:
    return 5;
  case X86SgxPageType::ShadowRest:
    return 6;
  case X86SgxPageType::Trimmed:
    return Trim;
  }
  llvm_unreachable("unknown EPCM page type");
}
constexpr X86SgxPageType Types[]{
    X86SgxPageType::SECS,      X86SgxPageType::TCS,
    X86SgxPageType::Regular,   X86SgxPageType::VersionArray,
    X86SgxPageType::Trimmed,   X86SgxPageType::ShadowFirst,
    X86SgxPageType::ShadowRest};

Cipher::Header header(llvm::ArrayRef<uint8_t> PCMD, uint64_t Linear,
                      uint64_t EID) {
  // The MAC header is private to the processor. Bind SECINFO, the actual
  // owner's EID, the linear address and every reserved byte in the PCMD.
  Cipher::Header H{};
  std::copy_n(PCMD.begin(), 64, H.begin());
  le::write64le(H.data() + 64, EID);
  le::write64le(H.data() + 72, Linear);
  std::copy_n(PCMD.begin() + 72, 40, H.begin() + 80);
  return H;
}
} // namespace

llvm::Expected<X86ModeExecutionResult>
X86SgxExecution::pageIO(X86ModeState &S, X86PagedMemory &M, X86SgxPage &P,
                        X86SgxInstructionProgress &Progress, unsigned Size,
                        X86ModeExecutionResult Out) {
  auto &R = modeRegisters(S);
  auto &EPC = *M.sgxMemory();
  const bool Export = uint32_t(R.GPR[0]) == 11,
             Blocked = uint32_t(R.GPR[0]) == 7;
  const uint64_t Info = R.GPR[3], Target = R.GPR[1], Slot = R.GPR[2];
  auto Fault = [&](uint8_t Vector, uint64_t Address = 0,
                   MemoryAccessKind Kind = MemoryAccessKind::Write) {
    Out.Exception = Vector == 14
                        ? x86PageFault(0x8001, M.controls(), {Address, Kind, 0})
                        : X86MemoryException{Vector, 0, {}};
    return Out;
  };
  auto Finish = [&](unsigned Code, bool Carry = false) {
    R.GPR[0] = Code;
    R.RFlags = (R.RFlags & ~uint64_t{0x8d5}) | (Code ? (Carry ? 1 : 0x40) : 0);
    retireEnclaveLeaf(S, Size, Out);
    return Out;
  };
  if (Slot & 7)
    return Fault(13);
  auto Ready = resolveSupervisor(M, Out, Slot, MemoryAccessKind::Write,
                                 Progress.VersionSlot);
  if (!Ready)
    return Ready.takeError();
  if (!*Ready)
    return Out;
  auto &Versions =
      EPC.Package->Pages.at(*Progress.VersionSlot & ~uint64_t(PageMask));
  if (Versions.Physical == P.Physical)
    return Fault(13);
  Ready = readSupervisor(M, Out, Info, 32, Progress.PageInfo);
  if (!Ready)
    return Ready.takeError();
  if (!*Ready)
    return Out;
  const auto *I = Progress.PageInfo.data();
  const uint64_t Linear = le::read64le(I), Data = le::read64le(I + 8),
                 Meta = le::read64le(I + 16), Owner = le::read64le(I + 24);
  if ((Data & PageMask) || (Meta & 127) || (Export && (Linear || Owner)))
    return Fault(13);
  if (P.Valid != Export)
    return Fault(14, Target);
  if (!Versions.Valid || Versions.Type != X86SgxPageType::VersionArray)
    return Fault(14, Slot);
  auto *V = Versions.Bytes.data() + (*Progress.VersionSlot & PageMask);
  const uint64_t Prior = le::read64le(V);
  if (Export) {
    const auto PT = wireType(P.Type);
    uint64_t EID = 0;
    if (PT != SECS && PT != VA) {
      if (!P.Blocked)
        return Finish(10);
      if (!EPC.trackingComplete(P).value_or(false))
        return Finish(11);
      auto It = EPC.Package->Pages.find(P.OwnerSECS);
      if (It == EPC.Package->Pages.end() || !It->second.Valid ||
          It->second.Type != X86SgxPageType::SECS)
        return llvm::createStringError("EWB has no resident owner SECS");
      EID = It->second.EnclaveID;
    } else if (PT == SECS &&
               llvm::any_of(EPC.Package->Pages, [&](const auto &Entry) {
                 const auto &Child = Entry.second;
                 return Child.Valid &&
                        Child.Type != X86SgxPageType::VersionArray &&
                        Child.Type != X86SgxPageType::SECS &&
                        Child.OwnerSECS == P.Physical;
               }))
      return Finish(13);
    if (!EPC.Package->NextVersion)
      return llvm::createStringError("EPC paging version domain exhausted");

    // Check every destination before publishing ciphertext, metadata or a
    // version.
    auto Prepare =
        [&](uint64_t Address,
            unsigned Length) -> llvm::Expected<X86PagedMemory::PreparedStore> {
      auto Dest = M.prepareStore({Address, MemoryAccessKind::Write, 0}, Length);
      if (!Dest)
        return Dest.takeError();
      Out.SelfModifications.insert(Out.SelfModifications.end(),
                                   Dest->SelfModifications.begin(),
                                   Dest->SelfModifications.end());
      Out.Exception = Dest->Exception;
      Out.BackingFault = Dest->BackingFault;
      if (Out.BackingFault)
        Out.Status = X86LegacyExecutionStatus::BackingFault;
      return Dest;
    };
    auto PageDest = Prepare(Data, PageSize);
    if (!PageDest)
      return PageDest.takeError();
    if (Out.Exception || Out.BackingFault)
      return Out;
    auto MetaDest = Prepare(Meta, 128);
    if (!MetaDest)
      return MetaDest.takeError();
    if (Out.Exception || Out.BackingFault)
      return Out;
    auto LinearDest = Prepare(Info, 8);
    if (!LinearDest)
      return LinearDest.takeError();
    if (Out.Exception || Out.BackingFault)
      return Out;
    if (!EPC.Package->PagingCipher) {
      auto C = Cipher::create();
      if (!C)
        return C.takeError();
      EPC.Package->PagingCipher = std::move(*C);
    }
    std::array<uint8_t, 128> PCMD{};
    le::write64le(PCMD.data(), uint64_t(PT) << 8 | unsigned(P.Permissions) |
                                   (P.Pending ? 8 : 0) | (P.Modified ? 16 : 0) |
                                   (P.PermissionRestricted ? 32 : 0));
    le::write64le(PCMD.data() + 64, PT == SECS ? P.EnclaveID : EID);
    Cipher::Page Ciphertext;
    Cipher::Tag MAC;
    const auto Version = EPC.Package->NextVersion;
    auto Sealed = EPC.Package->PagingCipher->crypt(
        true, Version, header(PCMD, P.Linear, EID), P.Bytes, Ciphertext, MAC);
    if (!Sealed)
      return Sealed.takeError();
    llvm::copy(MAC, PCMD.begin() + 112);
    std::array<uint8_t, 8> Address{};
    le::write64le(Address.data(), P.Linear);
    M.commitStore(*PageDest, Ciphertext);
    M.commitStore(*MetaDest, PCMD);
    M.commitStore(*LinearDest, Address);
    // SDM EWB publishes the new version even when CF reports an occupied slot.
    EPC.Package->EvictedRoots.erase(Prior);
    if (PT == SECS) {
      EPC.Package->Epochs.erase(P.Physical);
      auto &Hidden = EPC.Package->EvictedRoots[Version];
      Hidden.EnclaveID = P.EnclaveID;
      Hidden.Launch = P.Launch;
      auto Measurement = EPC.Package->Measurements.extract(P.Physical);
      if (Measurement)
        Hidden.Measurement = std::move(Measurement.mapped());
    }
    le::write64le(V, Version);
    ++EPC.Package->NextVersion;
    EPC.Package->PageEpochs.erase(P.Physical);
    P.Valid = false;
    ++EPC.Package->Generation;
    return Finish(Prior ? 12 : 0, Prior != 0);
  }

  Ready = readSupervisor(M, Out, Meta, 128, Progress.SecurityInfo);
  if (!Ready)
    return Ready.takeError();
  if (!*Ready)
    return Out;
  const auto &PCMD = Progress.SecurityInfo;
  const uint64_t Flags = le::read64le(PCMD.data()), PT = (Flags >> 8) & 0xff;
  const bool Child = PT == Reg || PT == TCS || PT == Trim ||
                     (EPC.Features.cetMask() && (PT == 5 || PT == 6));
  uint64_t EID = 0;
  if (Child) {
    if (Owner & PageMask)
      return Fault(13);
    Ready = resolveSupervisor(M, Out, Owner, MemoryAccessKind::Read,
                              Progress.Source);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready)
      return Out;
    const auto &Root = EPC.Package->Pages.at(*Progress.Source);
    if (!Root.Valid || Root.Type != X86SgxPageType::SECS)
      return Fault(14, Owner, MemoryAccessKind::Read);
    EID = Root.EnclaveID;
  } else if (Owner)
    return Fault(13);
  Ready = readSupervisor(M, Out, Data, PageSize, Progress.Request);
  if (!Ready)
    return Ready.takeError();
  if (!*Ready)
    return Out;
  if (!Prior || !EPC.Package->PagingCipher)
    return Finish(9);
  Cipher::Page Encrypted;
  llvm::copy(Progress.Request, Encrypted.begin());
  Cipher::Tag MAC;
  std::copy_n(PCMD.begin() + 112, MAC.size(), MAC.begin());
  X86SgxPage New{.Physical = P.Physical};
  auto Accepted = EPC.Package->PagingCipher->crypt(
      false, Prior, header(PCMD, Linear, EID), Encrypted, New.Bytes, MAC);
  if (!Accepted)
    return Accepted.takeError();
  if (!*Accepted || PT >= std::size(Types))
    return Finish(9);
  if (PT == SECS) {
    auto Hidden = EPC.Package->EvictedRoots.find(Prior);
    if (Hidden == EPC.Package->EvictedRoots.end())
      return Finish(9);
    New.EnclaveID = Hidden->second.EnclaveID;
    New.Launch = Hidden->second.Launch;
    if (Hidden->second.Measurement)
      EPC.Package->Measurements.emplace(New.Physical,
                                        std::move(*Hidden->second.Measurement));
    EPC.Package->EvictedRoots.erase(Hidden);
  }
  New.OwnerSECS = Child ? *Progress.Source : 0;
  New.Linear = Linear;
  New.Type = Types[PT];
  New.Permissions = MemoryPermission(Flags & 7);
  New.Blocked = Blocked && Child;
  New.Pending = Flags & 8;
  New.Modified = Flags & 16;
  New.PermissionRestricted = Flags & 32;
  if (New.Blocked || New.Modified || New.PermissionRestricted)
    New.TrackingComplete = true;
  le::write64le(V, 0);
  P = std::move(New);
  ++EPC.Package->Generation;
  return Finish(0);
}
} // namespace neverd::analysis::detail

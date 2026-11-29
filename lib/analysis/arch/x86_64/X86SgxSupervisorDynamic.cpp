//===- X86SgxSupervisorDynamic.cpp - SGX2 page administration ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Serialized EAUG, EMODPR and EMODT retain operand translations until the
/// corresponding EPCM change can commit.
//===----------------------------------------------------------------------===//

#include "X86ModeState.h"
#include "X86SgxExecution.h"

#include "llvm/Support/Endian.h"

namespace neverd::analysis::detail {
using namespace translate;
namespace le = llvm::support::endian;

llvm::Expected<X86ModeExecutionResult>
X86SgxExecution::modifySupervisor(X86ModeState &S, X86PagedMemory &M,
                                  X86SgxPage &P,
                                  X86SgxInstructionProgress &Progress,
                                  unsigned Size, X86ModeExecutionResult Out) {
  auto &EPC = *M.sgxMemory();
  auto &R = modeRegisters(S);
  const bool Augment = uint32_t(R.GPR[0]) == 13,
             Restrict = uint32_t(R.GPR[0]) == 14;
  const uint64_t Info = R.GPR[3], Dest = R.GPR[1];
  constexpr uint64_t PageSize = X86SgxPage::Size;
  auto GP = [&] {
    Out.Exception = X86MemoryException{13, 0, {}};
    return Out;
  };
  auto PF = [&](uint64_t Address, MemoryAccessKind Kind) {
    Out.Exception = x86PageFault(0x8001, M.controls(), {Address, Kind, 0});
    return Out;
  };
  auto Finish = [&](uint32_t Status) {
    if (!Augment) {
      R.GPR[0] = Status;
      R.RFlags = (R.RFlags & ~uint64_t{0x8d5}) | (Status ? 0x40 : 0);
    }
    if (!Status)
      ++EPC.Package->Generation;
    retireEnclaveLeaf(S, Size, Out);
    return Out;
  };
  uint64_t Security = Info, Linear = 0, Root = 0;
  if (Augment) {
    auto Ready = readSupervisor(M, Out, Info, 32, Progress.PageInfo);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready)
      return Out;
    const auto *PI = Progress.PageInfo.data();
    Linear = le::read64le(PI);
    Security = le::read64le(PI + 16);
    Root = le::read64le(PI + 24);
    if (((Linear | Root) & (PageSize - 1)) || (Security & 63) ||
        le::read64le(PI + 8))
      return GP();
    Ready = resolveSupervisor(M, Out, Root, MemoryAccessKind::Read,
                              Progress.Source);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready)
      return Out;
    if (P.Valid)
      return PF(Dest, MemoryAccessKind::Write);
  }
  uint64_t Flags = 0x203; // implicit EAUG SECINFO is a regular, RW page.
  if (!Augment || Security) {
    auto Ready = readSupervisor(M, Out, Security, 64, Progress.SecurityInfo);
    if (!Ready)
      return Ready.takeError();
    if (!*Ready)
      return Out;
    Flags = le::read64le(Progress.SecurityInfo.data());
    if ((Flags & ~uint64_t{0xff3f}) ||
        llvm::any_of(llvm::ArrayRef(Progress.SecurityInfo).drop_front(8),
                     [](uint8_t Byte) { return Byte != 0; }))
      return GP();
  }
  const unsigned Type = Flags >> 8;
  if (Augment) {
    if (Security &&
        (!(M.controls().CR4 & (1u << 23)) || !EPC.Features.cetMask() ||
         (Type != 5 && Type != 6) || (Flags & 7) != 3))
      return GP();
    const auto &Owner = EPC.Package->Pages.at(*Progress.Source);
    if (!Owner.Valid || Owner.Type != X86SgxPageType::SECS)
      return PF(Root, MemoryAccessKind::Read);
    const uint64_t Base = le::read64le(Owner.Bytes.data() + 8);
    const uint64_t Extent = le::read64le(Owner.Bytes.data());
    if (!(Owner.Bytes[48] & 1) || Linear - Base >= Extent ||
        (Security && (Linear == Base || Linear - Base == Extent - PageSize)))
      return GP();
    X86SgxPage New{.Physical = P.Physical,
                   .Linear = Linear,
                   .OwnerSECS = Owner.Physical,
                   .Permissions =
                       MemoryPermission::Read | MemoryPermission::Write,
                   .Pending = true};
    if (Type == 5) {
      New.Type = X86SgxPageType::ShadowFirst;
      le::write64le(New.Bytes.data() + PageSize - 8,
                    (Linear + PageSize) | ((Owner.Bytes[48] >> 2) & 1));
    } else if (Type == 6)
      New.Type = X86SgxPageType::ShadowRest;
    P = std::move(New);
    return Finish(0);
  }
  if ((Restrict && (Flags & 3) == 2) || (!Restrict && Type != 1 && Type != 4))
    return GP();
  if (!P.Valid)
    return PF(Dest, MemoryAccessKind::Write);
  const bool Regular = P.Type == X86SgxPageType::Regular;
  if (!Restrict && !Regular &&
      !(Type == 4 &&
        (P.Type == X86SgxPageType::TCS || x86SgxShadowPage(P.Type))))
    return PF(Dest, MemoryAccessKind::Write);
  if (P.Pending || P.Modified)
    return Finish(20);
  if (Restrict && !Regular)
    return PF(Dest, MemoryAccessKind::Write);
  const auto It = EPC.Package->Pages.find(P.OwnerSECS);
  if (It == EPC.Package->Pages.end() || !It->second.Valid ||
      It->second.Type != X86SgxPageType::SECS)
    return llvm::createStringError("SGX2 target has no resident SECS");
  if (!(It->second.Bytes[48] & 1))
    return GP();
  P.PermissionRestricted = Restrict;
  EPC.requireTracking(P);
  if (Restrict)
    P.Permissions = MemoryPermission(uint8_t(P.Permissions) & (Flags & 7));
  else {
    P.Modified = true;
    P.Permissions = MemoryPermission::None;
    P.Type = Type == 1 ? X86SgxPageType::TCS : X86SgxPageType::Trimmed;
  }
  return Finish(0);
}
} // namespace neverd::analysis::detail

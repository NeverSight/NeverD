//===- X86SgxLaunch.cpp - SGX enclave launch -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate the public SGX SIGSTRUCT and measured SECS. The platform provides
/// the launch public-key hash and any processor-specific EINITTOKEN key.
//===----------------------------------------------------------------------===//

#include "X86ModeState.h"
#include "X86SgxExecution.h"

#include "neverd/translate/X86/X86SgxKeyPlatform.h"

#include "llvm/ADT/APInt.h"
#include "llvm/Support/Endian.h"

namespace neverd::analysis::detail {
using namespace translate;
namespace {
namespace le = llvm::support::endian;
constexpr unsigned ModulusBytes = 384, SigSize = 1808, TokenSize = 304;
bool zero(llvm::ArrayRef<uint8_t> Range) {
  return llvm::all_of(Range, [](uint8_t V) { return V == 0; });
}

llvm::APInt integer(llvm::ArrayRef<uint8_t> Bytes) {
  std::array<uint64_t, ModulusBytes / 8> Words;
  for (unsigned I = 0; I < Words.size(); ++I)
    Words[I] = le::read64le(Bytes.data() + I * 8);
  return llvm::APInt(ModulusBytes * 8, Words);
}

bool validHeader(llvm::ArrayRef<uint8_t> Sig, const X86SgxFeatures &Features) {
  constexpr uint8_t Header[]{6, 0, 0, 0, 0xe1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
  constexpr uint8_t Header2[]{1,    1, 0, 0, 0x60, 0, 0, 0,
                              0x60, 0, 0, 0, 1,    0, 0, 0};
  const auto Vendor = le::read32le(Sig.data() + 16);
  const auto HashType = le::read32le(Sig.data() + 44);
  return Sig.take_front(16) == llvm::ArrayRef(Header) &&
         (!Vendor || Vendor == 0x8086) &&
         Sig.slice(24, 16) == llvm::ArrayRef(Header2) &&
         le::read32le(Sig.data() + 512) == 3 &&
         HashType <= unsigned(Features.SHA384Measurements) &&
         zero(Sig.slice(48, 80)) && !(Sig[908] & ~Features.cetMask()) &&
         !(Sig[909] & ~Features.cetMask()) && zero(Sig.slice(910, 2)) &&
         (HashType || zero(Sig.slice(992, 16))) && zero(Sig.slice(1028, 12));
}

bool validSignature(llvm::ArrayRef<uint8_t> Sig,
                    llvm::ArrayRef<uint8_t> Digest) {
  const auto N = integer(Sig.slice(128, ModulusBytes));
  const auto Signature = integer(Sig.slice(516, ModulusBytes));
  if (!N.isNegative() || !N[0] || Signature.uge(N))
    return false;
  // At most two 3072-bit factors. All operands, including Q1/Q2, are public.
  constexpr unsigned ProductBits = ModulusBytes * 16;
  const auto S = Signature.zext(ProductBits), M = N.zext(ProductBits);
  llvm::APInt Q, R;
  llvm::APInt::udivrem(S * S, M, Q, R);
  if (Q != integer(Sig.slice(1040, ModulusBytes)).zext(ProductBits))
    return false;
  llvm::APInt::udivrem(S * R, M, Q, R);
  if (Q != integer(Sig.slice(1424, ModulusBytes)).zext(ProductBits))
    return false;
  const bool Wide = Digest.size() == 48;
  const std::array<uint8_t, 19> DER{0x30,
                                    uint8_t(17 + Digest.size()),
                                    0x30,
                                    0x0d,
                                    0x06,
                                    0x09,
                                    0x60,
                                    0x86,
                                    0x48,
                                    0x01,
                                    0x65,
                                    0x03,
                                    0x04,
                                    0x02,
                                    uint8_t(Wide ? 2 : 1),
                                    0x05,
                                    0x00,
                                    0x04,
                                    uint8_t(Digest.size())};
  std::array<uint8_t, ModulusBytes> Encoded;
  Encoded.fill(0xff);
  Encoded[0] = 0;
  Encoded[1] = 1;
  auto End = std::copy_backward(Digest.begin(), Digest.end(), Encoded.end());
  End = std::copy_backward(DER.begin(), DER.end(), End);
  *--End = 0;
  std::reverse(Encoded.begin(), Encoded.end());
  return R == integer(Encoded).zext(ProductBits);
}
} // namespace

llvm::Expected<X86ModeExecutionResult> X86SgxExecution::initialize(
    X86ModeState &S, X86PagedMemory &M, X86SgxPage &Page,
    X86SgxInstructionProgress &Progress, unsigned InstructionSize,
    X86ModeExecutionResult Out, const std::function<bool()> &LaunchEvent) {
  auto &R = modeRegisters(S);
  auto &EPC = *M.sgxMemory();
  auto Finish = [&](uint32_t Code) {
    R.GPR[0] = Code;
    R.RFlags = (R.RFlags & ~uint64_t{0x8d5}) | (Code ? 0x40 : 0);
    retireEnclaveLeaf(S, InstructionSize, Out);
    return Out;
  };
  auto Unbound = [&](const char *Why) {
    Out.Status = X86LegacyExecutionStatus::ModeUnavailable;
    Out.OwnerError = Why;
    return Out;
  };
  auto Read = readSupervisor(M, Out, R.GPR[3], SigSize, Progress.Request);
  if (!Read)
    return Read.takeError();
  if (!*Read)
    return Out;
  Read = readSupervisor(M, Out, R.GPR[2], TokenSize, Progress.SecurityInfo);
  if (!Read)
    return Read.takeError();
  if (!*Read)
    return Out;
  const llvm::ArrayRef<uint8_t> Sig(Progress.Request),
      Token(Progress.SecurityInfo);
  if (!validHeader(Sig, EPC.Features))
    return Finish(1);
  if (LaunchEvent && LaunchEvent())
    return Finish(128);
  const bool WideSignature = le::read32le(Sig.data() + 44) != 0;
  if (WideSignature && !EPC.Features.SHA384SignatureHash48)
    return Unbound("EINIT requires the CPU's SHA-384 SIGSTRUCT layout");
  X86SgxMemory::BuildHash Signed(WideSignature);
  Signed.update(Sig.take_front(128));
  Signed.update(Sig.slice(900, 128));
  if (!validSignature(Sig, Signed.result()))
    return Finish(8);
  if (!Page.Valid || Page.Type != X86SgxPageType::SECS) {
    Out.Exception = x86PageFault(0x8001, M.controls(),
                                 {R.GPR[1], MemoryAccessKind::Write, 0});
    return Out;
  }
  uint8_t *SECS = Page.Bytes.data();
  const auto Attr = le::read64le(SECS + 48);
  if (Attr & 1) {
    Out.Exception = X86MemoryException{13, 0, {}};
    return Out;
  }
  if (!(Attr & X86SgxFeatures::KSS) && !zero(Sig.slice(912, 16)))
    return Finish(1);
  const bool Wide = Attr & X86SgxFeatures::SHA384;
  auto Measurement = EPC.buildingMeasurementBytes(Page.Physical);
  if (!Measurement)
    return Unbound("EINIT requires the complete build measurement");
  if (Sig.slice(960, Measurement->size()) != llvm::ArrayRef(*Measurement))
    return Finish(4);
  if (Wide != WideSignature)
    return Finish(1);
  const auto Modulus = Sig.slice(128, ModulusBytes);
  X86SgxMemory::BuildHash SignerHash(Wide);
  SignerHash.update(Modulus);
  const auto Signer = SignerHash.result();
  for (unsigned I = 0; I < 16; ++I)
    if ((SECS[48 + I] ^ Sig[928 + I]) & Sig[944 + I])
      return Finish(2);
  if ((le::read32le(SECS + 20) ^ le::read32le(Sig.data() + 900)) &
      le::read32le(Sig.data() + 904))
    return Finish(2);
  if ((SECS[32] ^ Sig[908]) & Sig[909])
    return Finish(2);
  const bool TokenValid = Token[0] & 1;
  if ((Attr & X86SgxFeatures::InitToken) || !TokenValid) {
    const auto Denied = (Attr & X86SgxFeatures::InitToken) ? 2 : 16;
    if (!EPC.Features.LaunchKeyHash)
      return Unbound("EINIT requires IA32_SGXLEPUBKEYHASH");
    if (llvm::ArrayRef(Signer).take_front(32) !=
        llvm::ArrayRef(*EPC.Features.LaunchKeyHash))
      return Finish(Denied);
    if (EPC.Features.SHA384Measurements) {
      if (!EPC.Features.LaunchKeyHashHigh)
        return Unbound("EINIT requires IA32_SGXLEPUBKEYHASH[4..5]");
      if (Wide ? llvm::ArrayRef(Signer).drop_front(32) !=
                     llvm::ArrayRef(*EPC.Features.LaunchKeyHashHigh)
               : !zero(*EPC.Features.LaunchKeyHashHigh))
        return Finish(Denied);
    }
  }
  if (TokenValid) {
    if ((Token[240] & 2) && !(Attr & 2))
      return Finish(16);
    const unsigned Slot = EPC.Features.SHA384Measurements ? 48 : 32;
    if (le::read32le(Token.data()) > (EPC.Features.SGX256 ? 3u : 1u) ||
        !zero(Token.slice(4, 44)) || !zero(Token.slice(64 + Slot, 64 - Slot)) ||
        !zero(Token.slice(128 + Slot, 64 - Slot)) ||
        (Token[212] & ~EPC.Features.cetMask()) || !zero(Token.slice(213, 23)))
      return Finish(16);
    if (!EPC.Package->Keys)
      return Unbound("EINIT requires a CPU SVN and launch-key provider");
    if (!EPC.Package->Keys->acceptsCPUSVN(
            std::span<const uint8_t, 16>(Token.data() + 192, 16)))
      return Finish(32);
    auto Verified = EPC.Package->Keys->verifyLaunchMAC(
        std::span<const uint8_t, TokenSize>(Token.data(), TokenSize));
    if (!Verified)
      return Verified.takeError();
    if (!*Verified)
      return Finish(16);
    if (EPC.Features.SGX256) {
      if (!EPC.Features.LaunchToken256)
        return Unbound("EINIT requires IA32_SGXLECONFIG[0]");
      if (*EPC.Features.LaunchToken256 != bool(Token[0] & 2))
        return Finish(16);
    }
    if (Token.slice(64, Measurement->size()) != llvm::ArrayRef(*Measurement) ||
        Token.slice(128, Signer.size()) != llvm::ArrayRef(Signer) ||
        (!Wide && Slot == 48 &&
         (!zero(Token.slice(96, 16)) || !zero(Token.slice(160, 16)))))
      return Finish(4);
    if (Token.slice(48, 16) != llvm::ArrayRef(SECS + 48, 16))
      return Finish(2);
  }
  Page.Launch.emplace();
  if (Wide) {
    auto &Full = Page.Launch->WideMeasurements.emplace();
    llvm::copy(*Measurement, Full.MREnclave.begin());
    llvm::copy(Signer, Full.MRSigner.begin());
    llvm::copy(llvm::SHA256::hash(*Measurement), SECS + 64);
    llvm::copy(llvm::SHA256::hash(Modulus), SECS + 128);
  } else {
    llvm::copy(*Measurement, SECS + 64);
    llvm::copy(Signer, SECS + 128);
  }
  std::copy_n(Sig.data() + 1024, 4, SECS + 256);
  std::copy_n(Sig.data() + 912, 16, Page.Launch->FamilyID.begin());
  std::copy_n(Sig.data() + 1008, 16, Page.Launch->ExtendedProductID.begin());
  SECS[48] |= 1;
  EPC.Package->Measurements.erase(Page.Physical);
  ++EPC.Package->Generation;
  return Finish(0);
}
} // namespace neverd::analysis::detail

//===- CodeGenAArch64.cpp - AArch64 target feature detection ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// AArch64 target CPU and feature-string detection for code generation.
/// Enables NEON plus the optional extensions (crypto AES/SHA2, SVE, CRC,
/// pointer authentication, MTE) actually referenced by the recompiled module.
///
//===----------------------------------------------------------------------===//

#include "../CodeGenDetail.h"

#include "neverd/backend/llvm/AArch64/AArch64SourceResultCall.h"
#include "neverd/ir/intrinsics/AArch64/AArch64MemoryTag.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVECPA.h"

namespace neverd {

std::pair<std::string, std::string>
detectTargetFeaturesAArch64(const std::set<std::string> &Names) {
  auto Has = [&](const char *P) { return anyContains(Names, P); };

  std::string F = "+neon";
  // Half-precision (FEAT_FP16) arithmetic: without +fullfp16 the backend
  // softens `half` ops to float (or aborts on the vector forms), so fp16
  // fadd/fmul/... on .8h/.4h lanes would not match hardware.  (Same gating idea
  // as +sha3/+sm4.)
  if (Has(kUsesHalfMarker))
    F += ",+fullfp16";
  // FEAT_LSE128 provides the pair exchange/set/clear instructions selected
  // from i128 atomicrmw operations.
  if (Has(kUsesLSE128Marker))
    F += ",+lse128";
  // PMULL64 (@llvm.aarch64.neon.pmull64) is gated behind the AES/PMULL feature
  // even though it lives under the neon namespace; without +aes the backend
  // cannot select AArch64ISD::PMULL and aborts.  (p8 pmull is base NEON.)
  if (Has("aarch64.crypto.aes") || Has("pmull64"))
    F += ",+aes";
  if (Has("aarch64.crypto.sha"))
    F += ",+sha2";
  // SHA512 (sha512h/h2/su0/su1) is gated behind the separate FeatureSHA3; +sha2
  // alone cannot select these and the backend aborts.  (Without this the lift
  // would be forced to a placeholder — see CodeGenARM's +fp-armv8 fix, #276.)
  if (Has("aarch64.crypto.sha512"))
    F += ",+sha3";
  // SM3 (sm3partw1/2/ss1/tt1a..2b) and SM4 (sm4e/sm4ekey) need FeatureSM4
  // (which implies SM3).
  if (Has("aarch64.crypto.sm3") || Has("aarch64.crypto.sm4"))
    F += ",+sm4";
  // FJCVTZS (FEAT_JSCVT, @llvm.aarch64.fjcvtzs) needs FeatureJS; without
  // +jsconv the backend cannot select the `fjcvtzs` instruction.
  if (Has("aarch64.fjcvtzs"))
    F += ",+jsconv";
  // BFMMLA is a FEAT_BF16 instruction.  Its LLVM intrinsic is otherwise
  // well-typed but cannot be selected by the generic AArch64 subtarget.
  if (Has("aarch64.neon.bfmmla"))
    F += ",+bf16";
  if (Has("aarch64.neon.famax") || Has("aarch64.neon.famin"))
    F += ",+faminmax";
  if (Has("aarch64.sve"))
    F += ",+sve";
  for (const auto &Operation : aarch64_sve::kCPAOperations)
    if (Has(Operation.MachineAsm)) {
      F += aarch64_sve::kCPATargetFeatures;
      break;
    }
  if (Has("aarch64.crc32"))
    F += ",+crc";
  bool NeedsPAuth = Has(kAArch64PAuthIntrinsicPattern) ||
                    Has(kAArch64PAuthLLVMIntrinsicPattern) ||
                    Has(kResultCallIA) || Has(kResultCallIB);
  for (const auto &Operation : kAArch64PAuthOperations)
    NeedsPAuth |= Has(Operation.Mnemonic);
  bool NeedsPAuthLR = false;
  for (const auto &Operation : kAArch64PAuthLROperations)
    NeedsPAuthLR |= Has(Operation.MachineAsm);
  NeedsPAuth |= NeedsPAuthLR;
  if (NeedsPAuth)
    F += kAArch64PAuthTargetFeature;
  if (NeedsPAuthLR)
    F += kAArch64PAuthLRTargetFeature;
  bool NeedsMTE = Has("aarch64.mte") || Has("aarch64.addg") ||
                  Has("aarch64.subg") || Has("aarch64.stg") ||
                  Has("aarch64.ldg") || Has("irg") || Has("gmi");
  for (const auto &Op : aarch64_mte::Operations)
    NeedsMTE = NeedsMTE || Names.contains(Op.MachineAsm);
  if (NeedsMTE)
    F += ",+mte";
  // MOPS phase instructions currently survive lifting as target inline asm.
  // Seeing one proves the input binary requires FEAT_MOPS; enable the feature
  // so patch-mode code generation accepts and preserves the instruction.
  if (Has("setp") || Has("setm") || Has("sete") || Has("cpyf") || Has("cpyp") ||
      Has("cpym") || Has("cpye"))
    F += ",+mops";
  return {"generic", F};
}

} // namespace neverd

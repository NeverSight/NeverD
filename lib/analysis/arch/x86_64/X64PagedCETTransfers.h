//===- X64PagedCETTransfers.h - CET interrupt transfers ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// IA-32e IDT and IRET shadow-stack effects. The paged writer journals
/// memory accesses and publishes the staged CET registers only on success.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDCETTRANSFERS_H
#define NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDCETTRANSFERS_H

#include "neverd/analysis/arch/x86_64/X64PagedEventDelivery.h"
#include "neverd/translate/X86/X86SgxMemory.h"

#include "llvm/Support/MathExtras.h"

namespace neverd::analysis::detail {

struct X64PagedCETTransfer {
  using UserBank = translate::X86SgxCETState;
  using Token = X64PagedEventContinuation::Access::Token;
  UserBank Live;
  translate::X86SystemCETState System;
  unsigned AddressBits, MaximumBits;
  uint64_t TargetSSP = 0;

  uint64_t &control(unsigned CPL) {
    return CPL == 3 ? Live.UserCET : System.SupervisorCET;
  }

  template <class Writer>
  void prepare(Writer &W, unsigned OldCPL, unsigned NewCPL, unsigned IST) {
    if (!(control(NewCPL) & UserBank::Shadow))
      return;
    if (IST)
      TargetSSP = W.cetRead(System.InterruptSSPTable + IST * 8, 0, false);
    else
      TargetSSP = OldCPL == NewCPL ? Live.SSP : System.PrivilegeSSP[NewCPL];
  }

  template <class Writer>
  void enter(Writer &W, uint16_t OldCS, uint64_t OldLIP, unsigned NewCPL,
             unsigned IST) {
    const unsigned OldCPL = OldCS & 3;
    const bool Inner = OldCPL != NewCPL;
    if (Inner && OldCPL == 3 && (Live.UserCET & UserBank::Shadow))
      System.PrivilegeSSP[3] = llvm::SignExtend64(Live.SSP, MaximumBits);
    auto &Config = control(NewCPL);
    if (Config & UserBank::Shadow) {
      if (Inner || IST) {
        // A supervisor token and the three possible qwords below it fit in
        // the same naturally aligned 32-byte region (Intel SDM, INT n).
        if ((TargetSSP & 31) != 24 ||
            W.cetToken(TargetSSP, NewCPL, Token::Claim) != TargetSSP)
          return W.cetFault(13, 0);
      }
      const auto OldSSP = Live.SSP;
      if (!Inner)
        W.cetStore(TargetSSP - 4, 0, 4, NewCPL);
      Live.SSP = TargetSSP & ~uint64_t{7};
      if (!Inner || OldCPL != 3) {
        W.cetStore(Live.SSP - 8, OldCS, 8, NewCPL);
        W.cetStore(Live.SSP - 16, OldLIP, 8, NewCPL);
        W.cetStore(Live.SSP - 24, OldSSP, 8, NewCPL);
        Live.SSP -= 24;
      }
    }
    if (Config & UserBank::IBT)
      Config = (Config & ~UserBank::Suppress) | UserBank::Tracker;
  }

  template <class Writer>
  void returnFrame(Writer &W, unsigned OldCPL, uint16_t NewCS, uint64_t NewLIP,
                   bool Compatibility, bool Interrupt) {
    const unsigned NewCPL = NewCS & 3;
    const bool OldShadow = control(OldCPL) & UserBank::Shadow;
    uint64_t Top = Live.SSP, Restored = Top;
    if (OldShadow) {
      if (Top & 7)
        return W.cetFault(21, 2);
      if (OldCPL == NewCPL || NewCPL != 3) {
        const auto CS = W.cetRead(Top + 16, OldCPL, true);
        const auto LIP = W.cetRead(Top + 8, OldCPL, true);
        Restored = W.cetRead(Top, OldCPL, true);
        if (CS != NewCS || LIP != NewLIP || (Restored & 3))
          return W.cetFault(21, 2);
        Top += 24;
      }
    }
    if (control(NewCPL) & UserBank::Shadow) {
      if (NewCPL == 3 && OldCPL != NewCPL)
        Restored = System.PrivilegeSSP[3];
      if (Compatibility
              ? Restored > UINT32_MAX
              : uint64_t(llvm::SignExtend64(Restored, AddressBits)) != Restored)
        return W.cetFault(13, 0);
      Live.SSP = Restored;
    } else if (OldShadow)
      Live.SSP = Top;
    // Only IRET can release an IST token on a same-privilege return.
    if (OldShadow && (OldCPL != NewCPL || (Interrupt && Restored != Top)))
      W.cetToken(Top, OldCPL, Token::Release);
  }
};

} // namespace neverd::analysis::detail

#endif // NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64PAGEDCETTRANSFERS_H

//===- X86ExtendedFeatureDisable.h - Per-CPU XFD state ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// IA32_XFD and IA32_XFD_ERR for CPUID.D components advertising XFD.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TRANSLATE_X86_X86EXTENDEDFEATUREDISABLE_H
#define NEVERD_TRANSLATE_X86_X86EXTENDEDFEATUREDISABLE_H

#include <cstdint>

namespace neverd::translate {

struct X86ExtendedFeatureDisable {
  static constexpr uint32_t ControlMSR = 0x1c4, ErrorMSR = 0x1c5;
  uint64_t Supported = 0, Disabled = 0, Error = 0;
  bool operator==(const X86ExtendedFeatureDisable &) const = default;

  constexpr bool valid() const {
    return !(Supported & 3) && !((Disabled | Error) & ~Supported);
  }
  static constexpr bool ownsMSR(uint32_t Index) {
    return Index == ControlMSR || Index == ErrorMSR;
  }
  constexpr bool write(uint32_t Index, uint64_t Value) {
    if (!ownsMSR(Index) || (Value & ~Supported))
      return false;
    (Index == ControlMSR ? Disabled : Error) = Value;
    return true;
  }
  /// An XFD-induced #NM overwrites XFD_ERR. An unaffected instruction and
  /// a #NM due to CR0.TS preserve its previous value (Intel SDM 1, 13.14).
  constexpr bool faults(uint64_t Enabled, uint64_t Required) {
    const uint64_t Cause = Disabled & Enabled & Required;
    if (Cause)
      Error = Cause;
    return Cause != 0;
  }
};

} // namespace neverd::translate

#endif // NEVERD_TRANSLATE_X86_X86EXTENDEDFEATUREDISABLE_H

//===- AArch64LSUI.h - Unprivileged atomic memory operations ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64LSUI_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64LSUI_H

#include "neverd/ir/NdOps.h"

#include <cstdint>
#include <string>

namespace neverd {

/// FEAT_LSUI uses different access checks from LSE. The encoded word
/// carries the unprivileged operation, width and order, including the
/// discarded-result case where the acquire bit has no effect.
struct AArch64LSUI {
  uint32_t Word;

  constexpr bool compare() const { return (Word & 0xffa07c00u) == 0xc9807c00u; }
  constexpr unsigned operation() const { return (Word >> 12) & 15u; }
  constexpr bool valid() const {
    if ((Word & 0xbf200c00u) != 0x19200400u)
      return compare();
    // LDTADD, LDTCLR, LDTSET and SWPT. Do not infer other encodings from LSE.
    return operation() == 0 || operation() == 1 || operation() == 3 ||
           operation() == 8;
  }
  constexpr unsigned base() const { return (Word >> 5) & 31u; }
  constexpr unsigned source() const { return (Word >> 16) & 31u; }
  constexpr unsigned target() const { return Word & 31u; }
  constexpr unsigned bytes() const { return Word & (1u << 30) ? 8 : 4; }
  constexpr bool discard() const {
    return (compare() ? source() : target()) == 31;
  }
  constexpr bool tied() const { return compare() && !discard(); }
  constexpr bool acquireBit() const {
    return Word & (1u << (compare() ? 22 : 23));
  }
  constexpr bool release() const {
    return Word & (1u << (compare() ? 15 : 22));
  }
  constexpr NdMemoryOrdering ordering() const {
    const bool Acquire = acquireBit() && !discard();
    return release() ? (Acquire ? NdMemoryOrdering::AcquireRelease
                                : NdMemoryOrdering::Release)
                     : (Acquire ? NdMemoryOrdering::Acquire
                                : NdMemoryOrdering::Relaxed);
  }
  constexpr bool storeAlias() const {
    return !compare() && operation() != 8 && !acquireBit() && discard();
  }

  std::string mnemonic() const {
    const char *Order =
        acquireBit() ? (release() ? "al" : "a") : (release() ? "l" : "");
    if (compare())
      return std::string("cas") + Order + 't';
    if (operation() == 8)
      return std::string("swpt") + Order;
    return std::string(storeAlias() ? "stt" : "ldt") +
           (operation() == 0   ? "add"
            : operation() == 1 ? "clr"
                               : "set") +
           Order;
  }

  // Source, base, instruction word, [replacement for a tied CAS].
  // When Rs is XZR, the only CAS input other than the base is Rt.
  constexpr bool hasShape(unsigned Count, unsigned Result, unsigned Source,
                          unsigned Base, unsigned Encoding,
                          unsigned Replacement) const {
    return valid() && Count == (tied() ? 4u : 3u) &&
           Result == (discard() ? 0u : bytes()) && Source == bytes() &&
           Base == 8 && Encoding == 4 && (!tied() || Replacement == bytes());
  }

  // Changing SP to an ordinary pointer changes alignment and tag checks.
  static constexpr const char *UnsupportedSP =
      "unprivileged atomic requires the original SP base";
  static constexpr const char *Malformed =
      "malformed unprivileged AArch64 atomic";

  std::string assembly(bool C) const {
    const char View = bytes() == 8 ? 'x' : 'w';
    const auto Reg = [C](char I, char Width) {
      return C ? std::string("%") + Width + I
               : std::string("${") + I + ':' + Width + '}';
    };
    const std::string Zero = View == 'x' ? "xzr" : "wzr";
    const auto Input = Reg(discard() ? '0' : '1', View);
    const auto Result = discard() ? Zero : Reg('0', View);
    std::string Text = ".arch_extension lsui; " + mnemonic() + ' ';
    if (compare())
      Text += Result + ", " + (tied() ? Reg('3', View) : Input);
    else {
      Text += Input;
      if (!storeAlias())
        Text += ", " + Result;
    }
    return Text + ", [" + Reg(discard() ? '1' : '2', 'x') + "]";
  }
};

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64LSUI_H

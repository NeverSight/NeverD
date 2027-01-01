//===- SPURegisters.h - Cell SPU register words ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Expose all four 32-bit words of a register. Word zero is the preferred
/// slot used for scalar addresses and integers by the SPU ABI.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_SPU_SPUREGISTERS_H
#define NEVERD_LIFT_SPU_SPUREGISTERS_H

#include "neverd/decode/SPU/Instruction.h"

#include <bitset>
#include <cstdint>

namespace neverd::spu {

inline constexpr unsigned kWordsPerRegister = kQuadwordBytes / kWordBytes;
inline constexpr unsigned kLinkRegister = 0;
inline constexpr unsigned kStackRegister = 1;
inline constexpr unsigned kFirstArgument = 3;
inline constexpr unsigned kLastArgument = 74;
inline constexpr unsigned kFirstSaved = 80;
inline constexpr unsigned kArgumentCount = kLastArgument - kFirstArgument + 1;
/// Device call slots are numbered from the first word of r0, not the
/// biased offsets used for IR registers.
inline constexpr unsigned kFirstArgumentWord =
    kFirstArgument * kWordsPerRegister;
inline constexpr unsigned kArgumentWords = kArgumentCount * kWordsPerRegister;
// The scalar interface includes the earlier positions through the
// last observed preferred word. Their other lanes stay on the device.
using ArgumentWords = std::bitset<kArgumentWords>;
inline ArgumentWords scalarParameterWords(const ArgumentWords &Reads) {
  ArgumentWords Parameters;
  bool Present = false;
  for (unsigned A = kArgumentCount; A; --A) {
    const auto W = (A - 1) * kWordsPerRegister;
    Present |= Reads.test(W);
    if (Present)
      Parameters.set(W);
  }
  return Parameters;
}

/// The back chain and the caller's link save precede the parameter area.
inline constexpr unsigned kFrameHeaderBytes = 2 * kQuadwordBytes;

/// A quadword in the established frame or the caller's back chain and
/// link save area. Both regions must fit in one linear local store.
constexpr bool inFrame(int64_t Offset, int64_t FrameBytes) {
  return FrameBytes >= 0 &&
         FrameBytes <= kLocalStoreBytes - kFrameHeaderBytes &&
         !(FrameBytes % kQuadwordBytes) && Offset >= -FrameBytes &&
         Offset <= kFrameHeaderBytes - kQuadwordBytes &&
         !(Offset % kQuadwordBytes);
}

constexpr uint64_t word(unsigned Index, unsigned Lane = 0) {
  return (Index + 1) * kQuadwordBytes + Lane * kWordBytes;
}

inline constexpr uint64_t kPC = word(kRegisterCount);
/// The emulator stores FPSCR as a single quadword. It is volatile across
/// unknown calls and is never an incoming argument.
inline constexpr uint64_t kFPSCR = word(kRegisterCount + 1);

} // namespace neverd::spu

#endif // NEVERD_LIFT_SPU_SPUREGISTERS_H

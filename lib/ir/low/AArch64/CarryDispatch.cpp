//===- CarryDispatch.cpp - AArch64 detached code slots -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file Recognize a bounded, descending computed jump to local BTI slots.
//===----------------------------------------------------------------------===//

#include "CarryDispatch.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include <algorithm>
#include <iterator>

namespace neverd::aarch64 {
namespace {

bool fixedCode(const BinaryImage &Img, va_t Begin, va_t End) {
  const auto &K = *Img.AArch64LinuxKernel;
  if (!Img.hasExecutableCodeOwnerRange(Begin, End - Begin) ||
      K.mayPatchInstructions(Img, Begin, End))
    return false;
  const auto Data = Img.DataInCode.lower_bound(Begin);
  if (Data != Img.DataInCode.end() && *Data < End)
    return false;
  if (!K.exceptionSitesIn(Begin, End).empty())
    return false;
  const auto Key =
      std::lower_bound(K.JumpLabels.begin(), K.JumpLabels.end(), End,
                       [](const auto &R, va_t PC) { return R.Site < PC; });
  const auto Storage = std::lower_bound(
      K.ReplacementRanges.begin(), K.ReplacementRanges.end(), End,
      [](const auto &Range, va_t PC) { return Range.first < PC; });
  return (Key == K.JumpLabels.begin() || std::prev(Key)->Site < Begin) &&
         (Storage == K.ReplacementRanges.begin() ||
          std::prev(Storage)->second <= Begin);
}

// The detached prefix may update scratch or SIMD registers, but must leave
// the entire X selector untouched until CBZ. A W write also kills the proof.
bool preservesIndex(uint32_t W, unsigned Index) {
  if ((W & 0xffeffc00) == 0x4e081c00) // INS Vd.D[lane], Xn
    return true;
  return (W & 31) != Index &&
         ((W & 0xffeffc00) == 0x4e083c00 || // UMOV Xd, Vn.D[lane]
          (W & 0xfffffc00) == 0xdac00c00 || // REV Xd, Xn
          (W & 0xff800000) == 0x91000000);  // ADD Xd, Xn, #imm
}

} // namespace

std::optional<CarryDispatch> carryDispatch(const BinaryImage &Img,
                                           va_t Branch) {
  if (!Img.AArch64LinuxKernel || Branch < 12 || Branch > InvalidVA - 4)
    return std::nullopt;
  const auto *Prefix = Img.readVA(Branch - 12, 16);
  if (!Prefix)
    return std::nullopt;
  const uint32_t BR = readLE<uint32_t>(Prefix + 12);
  // BTI c permits computed jumps through the two ABI scratch registers.
  if (BR != kBR_X16 && BR != kBR_X17)
    return std::nullopt;
  const unsigned Temp = (BR >> 5) & 31;
  const uint32_t CBZ = readLE<uint32_t>(Prefix);
  const unsigned Index = CBZ & 31;
  const uint32_t ADR = readLE<uint32_t>(Prefix + 4);
  if (Index == Temp || Index == 31 || (CBZ & 0xff000000) != 0xb4000000 ||
      (ADR & (kADRP_Mask | 31)) != (kADR_Op | Temp) ||
      readLE<uint32_t>(Prefix + 8) !=
          (0xcb000c00 | Index << 16 | Temp << 5 | Temp)) // SUB ..., LSL #3
    return std::nullopt;
  constexpr auto Stride = CarryDispatch::Stride;
  const va_t Anchor = *decodePCRelativeAddress(ADR, Branch - 8);
  const va_t First = Branch + 4;
  const uint64_t Count = (Anchor - First) / Stride;
  if (Anchor <= First || Count < 3 ||
      Count > limits::kMaxScalarBranchFiniteValues ||
      (Anchor - First) % Stride || Anchor > InvalidVA - 4)
    return std::nullopt;

  const va_t Join =
      Branch - 12 + *branch::a64ConditionalBranchDisplacement(CBZ);
  if (Join < 24 || Join >= Branch - 12)
    return std::nullopt;
  const auto *Guard = Img.readVA(Join - 4, 4);
  if (!Guard || (readLE<uint32_t>(Guard) & 0xff00001f) != 0x54000002)
    return std::nullopt;
  const va_t Detached =
      Join - 4 +
      *branch::a64ConditionalBranchDisplacement(readLE<uint32_t>(Guard));
  if (Detached <= Join || Detached > Branch - 12 ||
      Branch - Detached > 4 * limits::ir::kAArch64EntryFillerWords)
    return std::nullopt;
  const auto &Starts = Img.AArch64LinuxKernel->EmbeddedTextStarts;
  const auto Next = std::lower_bound(Starts.begin(), Starts.end(), Detached);
  if (Next != Starts.end() && *Next <= Anchor)
    return std::nullopt;
  const auto *Code = Img.readVA(Detached, Anchor + 4 - Detached);
  if (!Code)
    return std::nullopt;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Detached));
  };
  for (va_t PC = Detached; PC < Branch - 12; PC += 4)
    if (!preservesIndex(word(PC), Index))
      return std::nullopt;
  // Each slot falls through after a SIMD lane move. Both exit branches
  // must return to precisely the fallthrough of the *same* carry guard.
  for (va_t PC = First; PC < Anchor; PC += Stride)
    if (word(PC) != kBTI_C || (word(PC + 4) & 0xffefbc00) != 0x6e080400)
      return std::nullopt;
  if (!branch::A64Branch.matches(word(Anchor)) ||
      branch::a64BranchTarget(word(Anchor), Anchor) != Join)
    return std::nullopt;

  // ADDS Xi, Xi, Xn; [SIMD copies]; B.HS detached. Carry out implies
  // Xi < Xn. Find the producer without crossing any write to Xi or NZCV.
  va_t Add = Join - 8;
  for (unsigned I = 0; I < Count && Add >= 20; ++I) {
    const auto *P = Img.readVA(Add, 4);
    if (!P || (readLE<uint32_t>(P) & 0xffe0fc00) != 0x4ea01c00)
      break;
    Add -= 4;
  }
  const va_t Begin = Add - 16;
  const auto *P = Img.readVA(Begin, 20);
  if (!P)
    return std::nullopt;
  const uint32_t Shift = readLE<uint32_t>(P);
  const unsigned N = Shift & 31;
  const unsigned Source = (Shift >> 5) & 31;
  const unsigned Amount = (Shift >> 16) & 31;
  const unsigned Limit = readLE<uint32_t>(P + 4) & 31;
  // LSR Wn, Wsrc, #nonzero makes Wn nonnegative, so signed LT selects
  // min(Wn, Count). The W write zero extends that bound into Xn.
  if (N == Index || N == 31 || Limit == Index || Limit == 31 || N == Limit ||
      Source == 31 || Source == Index || Amount == 0 ||
      (Shift & 0xffe0fc00) != 0x53007c00 || (UINT32_MAX >> Amount) < Count ||
      readLE<uint32_t>(P + 4) != (0x52800000 | Count << 5 | Limit) ||
      readLE<uint32_t>(P + 8) != (0x6b00001f | Limit << 16 | N << 5) ||
      readLE<uint32_t>(P + 12) != (0x1a80b000 | Limit << 16 | N << 5 | N) ||
      readLE<uint32_t>(P + 16) != (0xab000000 | N << 16 | Index << 5 | Index))
    return std::nullopt;
  if (!fixedCode(Img, Begin, Join) || !fixedCode(Img, Detached, Anchor + 4))
    return std::nullopt;
  return CarryDispatch{Begin, Join, Detached, Anchor};
}

} // namespace neverd::aarch64

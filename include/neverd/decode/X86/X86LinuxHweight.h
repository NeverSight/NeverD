//===- X86LinuxHweight.h - i386 Linux bit count registers -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_X86_X86LINUXHWEIGHT_H
#define NEVERD_DECODE_X86_X86LINUXHWEIGHT_H

#include "neverd/decode/Decoder.h"
#include "neverd/decode/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "capstone/capstone.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace neverd {

inline constexpr char kI386LinuxHweight32[] = "__sw_hweight32";

/// The Linux alternative to POPCNT takes EAX and returns just EAX. In
/// particular EDX survives the call and is not a second result. A stripped
/// kernel's export table gives the entry but no size. Prove the save,
/// straight-line register-only body and matching restore from that entry.
inline bool isI386LinuxHweight32(const BinaryImage &Image, const Symbol &S) {
  if (Image.Arch != Arch::X86 || S.Name != kI386LinuxHweight32 || !S.IsFunc ||
      S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated ||
      !isLinuxKernelTypeImage(Image) || Image.functionHasBytePatch(S.Addr))
    return false;
  // Do not look past a known extent or the file-backed segment.
  constexpr size_t MaxBytes = limits::decode::kMaxI386HweightBytes;
  const Segment *Seg = Image.getSegmentFor(S.Addr);
  if (!Seg || S.Addr - Seg->VA >= Seg->Data.size() ||
      S.Addr > UINT32_MAX - MaxBytes + 1)
    return false;
  const size_t Bytes =
      std::min<size_t>(MaxBytes, Seg->Data.size() - (S.Addr - Seg->VA));
  if (S.Size > Bytes)
    return false;
  const size_t Limit = S.Size ? S.Size : Bytes;
  const auto *Code = Image.readVA(S.Addr, Limit);
  // push %edx followed by mov %eax, %edx. The arithmetic sees only EAX.
  if (!Code || Limit < 5 || Code[0] != 0x52 || Code[1] != 0x89 ||
      Code[2] != 0xc2)
    return false;
  Decoder Dec;
  if (!Dec.init(Arch::X86))
    return false;
  for (size_t At = 3; At + 1 < Limit;) {
    if (Code[At] == 0x5a) { // pop edx
      const size_t End =
          At + 1 +
          (Code[At + 1] == 0xc3 ? 1 : getDirectBranchLength(Image.Arch));
      return At > 3 && End <= Limit && (!S.Size || S.Size == End) &&
             Image.isCodeRange(S.Addr, End) &&
             !Image.hasBytePatchIn(S.Addr, End) &&
             isX86LinuxPlainReturn(Image, S.Addr + At + 1);
    }
    DecodedInsn I;
    if (!Dec.decodeOne(Code + At, Limit - At, S.Addr + At, I) || !I.Size ||
        !I.Raw || !I.Raw->detail)
      return false;
    const auto &X = I.Raw->detail->x86;
    switch (I.Id) {
    case X86_INS_MOV:
    case X86_INS_SHR:
    case X86_INS_AND:
    case X86_INS_SUB:
    case X86_INS_ADD:
      break;
    case X86_INS_IMUL:
      if (X.op_count != 3)
        return false;
      break;
    default:
      return false;
    }
    for (unsigned N = 0; N != X.op_count; ++N) {
      const auto &Op = X.operands[N];
      if (Op.type != X86_OP_IMM &&
          !(Op.type == X86_OP_REG &&
            (Op.reg == X86_REG_EAX || Op.reg == X86_REG_EDX)))
        return false;
    }
    At += I.Size;
  }
  return false;
}

} // namespace neverd

#endif // NEVERD_DECODE_X86_X86LINUXHWEIGHT_H

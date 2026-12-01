//===- X64DirectBranchSites.cpp - Direct branches to chosen code ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "X64DirectBranchSites.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/support/ISAEncoding.h"

#include <cstdint>
#include <map>

namespace neverd {
namespace {

int64_t displacement32(const uint8_t *Bytes) {
  return static_cast<int32_t>(static_cast<uint32_t>(Bytes[0]) |
                              static_cast<uint32_t>(Bytes[1]) << 8 |
                              static_cast<uint32_t>(Bytes[2]) << 16 |
                              static_cast<uint32_t>(Bytes[3]) << 24);
}

} // namespace

std::vector<X64DirectBranchSite>
findX64DirectBranchSites(const BinaryImage &Img,
                         const std::set<va_t> &Targets) {
  std::vector<X64DirectBranchSite> Sites;
  if (Targets.empty())
    return Sites;
  // The slots a call or jump through `[rip + slot]` reaches a target by.
  std::map<va_t, va_t> Slots;
  for (const auto &[Slot, Code] : Img.ConstantCodeSlots)
    if (Targets.count(Code))
      Slots.emplace(Slot, Code);
  const va_t Lowest = *Targets.begin(), Highest = *Targets.rbegin();
  const auto Reaches = [&](va_t Target) {
    return Target >= Lowest && Target <= Highest && Targets.count(Target);
  };
  for (const Segment &Seg : Img.Segments) {
    if (!Seg.isExecutable())
      continue;
    const std::vector<uint8_t> &Bytes = Seg.Data;
    const size_t Size = Bytes.size();
    for (size_t I = 0; I < Size; ++I) {
      const uint8_t Byte = Bytes[I];
      const va_t At = Seg.VA + I;
      // jcc and jmp by an 8-bit displacement.
      if (((Byte >= x86::kJccShortBase && Byte <= x86::kJccShortEnd) ||
           Byte == x86::kJmpRel8) &&
          I + x86::kJccShortLen <= Size) {
        const va_t Target =
            At + x86::kJccShortLen +
            static_cast<int8_t>(Bytes[I + x86::kJccShortDispOffset]);
        if (Reaches(Target))
          Sites.push_back({At, Target, false});
      }
      // call and jmp by a 32-bit displacement.
      if ((Byte == x86::kCallRel32 || Byte == x86::kJmpRel32) &&
          I + x86::kCallRel32Len <= Size) {
        const va_t Target = At + x86::kCallRel32Len +
                            displacement32(&Bytes[I + x86::kRel32DispOffset]);
        if (Reaches(Target))
          Sites.push_back({At, Target, Byte == x86::kCallRel32});
      }
      if (Byte == x86::kTwoByteEscape && I + x86::kJccNearLen <= Size &&
          Bytes[I + 1] >= x86::kJccNearBase &&
          Bytes[I + 1] <= x86::kJccNearEnd) {
        const va_t Target = At + x86::kJccNearLen +
                            displacement32(&Bytes[I + x86::kJccNearDispOffset]);
        if (Reaches(Target))
          Sites.push_back({At, Target, false});
      }
      // call and jmp through a RIP-relative slot.
      if (Byte == x86::kJmpIndirectOp && !Slots.empty() &&
          I + x86::kJmpIndirectLen <= Size &&
          (Bytes[I + 1] == x86::kCallIndirectModRM ||
           Bytes[I + 1] == x86::kJmpIndirectModRM))
        if (const auto Found = Slots.find(
                At + x86::kJmpIndirectLen +
                displacement32(&Bytes[I + x86::kJmpIndirectDispOffset]));
            Found != Slots.end())
          Sites.push_back(
              {At, Found->second, Bytes[I + 1] == x86::kCallIndirectModRM});
    }
  }
  return Sites;
}

} // namespace neverd

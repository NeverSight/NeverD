//===- X86SgxXSave.cpp - Extended enclave register state -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Transfer standard-format CPUID.D components through the physical SSA pages
/// pinned at entry. Live vector lanes belong to the continuation register bank.
//===----------------------------------------------------------------------===//

#include "X86SgxExecution.h"

#include "neverd/ir/X86/X86MpxContext.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>

namespace neverd::analysis::detail {
using namespace translate;

bool X86SgxExecution::transferExtendedState(
    X86SgxMemory &EPC, X64ContinuationStateV1 &R, uint64_t XFRM,
    uint64_t XStateBV, const std::map<uint32_t, uint64_t> &Pages,
    std::optional<unsigned> RestoreLinearBits) {
  const bool Restore = RestoreLinearBits.has_value();
  constexpr uint32_t Size = X86SgxPage::Size;
  const auto Transfer = [&](uint32_t Offset,
                            llvm::MutableArrayRef<uint8_t> Live, bool Present) {
    while (!Live.empty()) {
      auto &Page = EPC.Package->Pages.at(Pages.at(Offset / Size));
      const auto Chunk = std::min<size_t>(Size - Offset % Size, Live.size());
      auto *SSA = Page.Bytes.data() + Offset % Size;
      if (!Restore)
        std::copy_n(Live.begin(), Chunk, SSA);
      if (Restore && Present)
        std::copy_n(SSA, Chunk, Live.begin());
      else
        std::fill_n(Live.begin(), Chunk, 0);
      Live = Live.drop_front(Chunk);
      Offset += Chunk;
    }
  };
  const auto Layout = EPC.Features.xsaveComponents();
  // Reject an invalid TILECFG before committing any live state for ERESUME.
  if (Restore && (XStateBV & (1u << 17))) {
    std::array<uint8_t, 64> Config;
    Transfer(EPC.Features.XSaveOffsets.at(17), Config, true);
    if (!EPC.validXStateImage(17, Config))
      return false;
  }
  for (const auto &C : Layout) {
    if (!(XFRM & C.mask()) || C.Bit == 9)
      continue;
    const bool Present = XStateBV & C.mask();
    if (C.Bit == 6 || C.Bit == 7) {
      const unsigned Width = C.Size / 16;
      for (unsigned I = 0; I != 16; ++I) {
        auto Register = llvm::MutableArrayRef(R.ZMM[I + (C.Bit == 7 ? 16 : 0)]);
        Transfer(C.Offset + I * Width, Register.take_back(Width), Present);
      }
    } else {
      auto &Reg = EPC.ExtendedRegisters.at(C.Bit);
      if (C.Bit == 4) {
        // BNDCSR has two registers in its 64-byte standard-format slot.
        Transfer(C.Offset, llvm::MutableArrayRef(Reg).take_front(16), Present);
        if (Restore) {
          auto Value = llvm::support::endian::read64le(Reg.data()) &
                       ~X86MpxConfigReserved;
          llvm::support::endian::write64le(
              Reg.data(), llvm::SignExtend64(Value, *RestoreLinearBits));
        }
      } else
        Transfer(C.Offset, Reg, Present);
      if (C.Bit == 17 && !Reg[0])
        std::fill(Reg.begin(), Reg.end(), 0);
    }
  }
  return true;
}
} // namespace neverd::analysis::detail

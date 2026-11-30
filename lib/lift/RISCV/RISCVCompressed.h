//===- RISCVCompressed.h - Integer RVC expansion ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Expand integer C encodings into the equivalent base word. The caller retains
/// the compressed PC and physical size for links and fallthrough.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LIFT_RISCV_RISCVCOMPRESSED_H
#define NEVERD_LIB_LIFT_RISCV_RISCVCOMPRESSED_H
#include "neverd/lift/RISCV/RISCVProfile.h"

#include <cstdint>
#include <optional>

namespace neverd::riscv {
namespace zcb {
enum : uint16_t {
#define NEVERD_RISCV_ZCB_FIELD(Name, Value) Name = Value,
#include "RISCVZcb.def"
};
} // namespace zcb

std::optional<uint32_t> expandBaseCompressed(uint16_t Half, bool RV64,
                                             const RISCVProfile &Profile);
std::optional<uint32_t> expandZcb(uint16_t Half, bool RV64,
                                  const RISCVProfile &Profile);

/// Zcb occupies two encoding spaces that C and Zca reserve.
inline std::optional<uint32_t> expandCompressed(uint16_t Half, bool RV64,
                                                const RISCVProfile &Profile) {
  if (Profile.Zcb && ((Half & zcb::MemoryMask) == zcb::MemoryForm ||
                      (Half & zcb::ArithmeticMask) == zcb::ArithmeticForm))
    return expandZcb(Half, RV64, Profile);
  return expandBaseCompressed(Half, RV64, Profile);
}
} // namespace neverd::riscv

#endif // NEVERD_LIB_LIFT_RISCV_RISCVCOMPRESSED_H

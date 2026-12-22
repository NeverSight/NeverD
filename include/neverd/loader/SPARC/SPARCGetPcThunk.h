//===- SPARCGetPcThunk.h - SPARC get-PC helper identity ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// GCC's SPARC position-independent code finds its global offset table with
/// a helper whose whole body is `retl; add %o7, %reg, %reg`: a call of it
/// adds the address of the call, which the call leaves in %o7, to the
/// register the caller loaded with the table's distance. The helper leaves
/// every other register as it was, and its caller's window is its own.
/// Names are not evidence.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_SPARC_SPARCGETPCTHUNK_H
#define NEVERD_LOADER_SPARC_SPARCGETPCTHUNK_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/Support/Endian.h"

#include <optional>

namespace neverd {
namespace sparc_thunk {
/// `jmpl %o7 + 8, %g0`, which `retl` stands for.
inline constexpr uint32_t ReturnFromLeaf = 0x81c3e008;
inline constexpr unsigned LinkRegister = 15;
inline constexpr unsigned StackPointer = 14;
inline constexpr unsigned FramePointer = 30;
inline constexpr unsigned ReturnAddress = 31;
} // namespace sparc_thunk

/// The register number (r1-r31) a call of the code at \p Address adds its
/// own address to, where that code is the get-PC helper.
inline std::optional<unsigned> sparcGetPcThunkRegister(const BinaryImage &Image,
                                                       va_t Address) {
  using namespace sparc_thunk;
  if (!isSPARC(Image.Arch) || Address % 4 || !Image.isCodeRange(Address, 8))
    return std::nullopt;
  const uint8_t *Bytes = Image.readVA(Address, 8);
  if (!Bytes || llvm::support::endian::read32be(Bytes) != ReturnFromLeaf)
    return std::nullopt;
  // add rs1, rs2, rd: op 2, op3 0, no immediate, nothing in the ASI field.
  const uint32_t Add = llvm::support::endian::read32be(Bytes + 4);
  if (Add >> 30 != 2 || ((Add >> 19) & 0x3f) != 0 || (Add & 0x3fe0) != 0)
    return std::nullopt;
  const unsigned Rd = (Add >> 25) & 31, Rs1 = (Add >> 14) & 31, Rs2 = Add & 31;
  const unsigned Other = Rs1 == LinkRegister   ? Rs2
                         : Rs2 == LinkRegister ? Rs1
                                               : 0;
  if (!Rd || Other != Rd || Rd == LinkRegister || Rd == StackPointer ||
      Rd == FramePointer || Rd == ReturnAddress)
    return std::nullopt;
  return Rd;
}
} // namespace neverd

#endif // NEVERD_LOADER_SPARC_SPARCGETPCTHUNK_H

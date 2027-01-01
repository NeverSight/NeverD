//===- FastAArch64Registers.cpp - AArch64 register cells -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the AArch64 register file into.
///
//===----------------------------------------------------------------------===//

#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/BinaryImage.h"

#include <cstdint>

using namespace neverd;
using namespace neverd::fast;

RegisterModel neverd::fast::aarch64RegisterModel(const BinaryImage &Image,
                                                 bool Go) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Arch::AArch64);
  Model.Convention = Image.abiFormat();
  // AAPCS64 leaves the bytes past an argument unspecified; Apple's
  // convention has the caller widen one narrower than four bytes to that.
  Model.ExtendedArgumentBytes = Model.Convention == BinaryFormat::MachO ? 4 : 0;
  // X0 to X30, the stack pointer, the program counter and the zero register
  // are eight bytes each. A vector register is two cells of eight, as a
  // scalar floating value fills the low one. The four condition flags are
  // one byte each. Scalable vector and predicate state is not followed: an
  // operation on it has no cell, and its function is left out.
  const uint64_t GeneralEnd = a64reg::XZR + 8;
  const uint64_t VectorEnd = a64reg::V(32);
  const uint32_t General = static_cast<uint32_t>(GeneralEnd / 8);
  const uint32_t Vector = static_cast<uint32_t>((VectorEnd - a64reg::V0) / 8);
  Model.Ranges.push_back({0, GeneralEnd, 0, 8});
  Model.Ranges.push_back({a64reg::V0, VectorEnd, General, 8});
  Model.Ranges.push_back(
      {a64reg::NFLAG, a64reg::VFLAG + 1, General + Vector, 1});
  Model.ReadIntrinsic = readAArch64Intrinsic;
  Model.MatchJumpTable = matchAArch64JumpTable;
  Model.FollowsInferredEnds = true;
  // The C library keeps the stack protector's value in a variable.
  if (Image.Format == BinaryFormat::ELF) {
    Model.ProtectorVariable = "__stack_chk_guard";
    Model.ProtectorFailure = "__stack_chk_fail";
  }
  Model.bindConvention();
  // AAPCS64 passes a variable argument list's further arguments as named
  // ones of their kind, a word each where its longs and pointers are eight
  // bytes; Apple's convention puts them all on the stack, and Windows
  // passes floating ones in integer registers.
  Model.FormatArguments =
      Image.Format == BinaryFormat::ELF && Image.Bits == Bitness::Bits64;
  // On those too a function that reads all eight floating argument registers
  // is shown with an open list: most only save what their callers keep there
  // and take no eight arguments.
  Model.ListsUseFloatRegisters = true;
  // AAPCS64 passes the arguments past its eight integer and eight floating
  // registers in words of eight bytes from where the call leaves the stack
  // pointer, and Windows passes a function's named arguments so too. Apple's
  // convention packs them at their own sizes, and Go's passes its words
  // above the one its caller saved the link register in; words from the
  // stack pointer describe neither, and an image whose Go module the loader
  // read lists none.
  if ((Image.abiFormat() == BinaryFormat::ELF ||
       Image.abiFormat() == BinaryFormat::COFF) &&
      !Go)
    Model.listStackArgumentsByLayout();
  // A result of two registers comes back in X0 and X1.
  uint32_t Second = UINT32_MAX;
  unsigned Within = 0;
  if (Model.locate(a64reg::X0 + 8, Second, Within))
    Model.IntegerResultHigh = Second;
  // ARM64EC code calls its call checkers through these slots, and the
  // image's x64 code is where a destination they are given goes on.
  Model.CallCheckers = Image.HybridCallCheckers;
  for (const HybridCodeRange &Range : Image.HybridCodeRanges)
    if (Range.Kind == HybridCodeKind::Amd64)
      Model.CheckedX64Code.push_back({Range.Start, Range.End});
  return Model;
}

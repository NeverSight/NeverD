//===- FastSPARCRegisters.cpp - SPARC register cells ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells the fast route cuts the SPARC register file into, and what the
/// route needs to know of the machine beside its convention. A table jump
/// reads an address from its table, or an offset from the table, as GCC's
/// position-independent code does.
///
//===----------------------------------------------------------------------===//

#include "../FastJumps.h"
#include "../FastRegisters.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SPARC/SPARCGetPcThunk.h"

#include <cstdint>
#include <optional>

using namespace neverd;
using namespace neverd::fast;

namespace {
// Linux gives %g7 to the thread; the value a function guards its frame
// with lies in the thread's control block, this far past what %g7 points
// to.
constexpr unsigned ThreadRegister = 7;
constexpr uint64_t GuardPastThread64 = 0x28, GuardPastThread32 = 0x14;

bool matchSPARCJumpTable(const ValueGraph &Values, unsigned AddressBytes,
                         Value Destination, JumpTableShape &Shape) {
  if (!matchGeneralJumpTable(Values, AddressBytes, Destination, Shape))
    return false;
  return Shape.Entries == JumpTableShape::Entry::Address ||
         (Shape.Entries == JumpTableShape::Entry::SignedOffset &&
          Shape.EntryBytes == 4 && Shape.Shift == 0);
}
} // namespace

RegisterModel neverd::fast::sparcRegisterModel(const BinaryImage &Image) {
  RegisterModel Model;
  Model.Target = &getTargetRegInfo(Image.Arch);
  Model.Convention = Image.abiFormat();
  // r0-r31, the program counter and Y lie one after another from the slot
  // of %g0 on, eight bytes apart whatever their width; a register of four
  // bytes is the first cell of its slot. The condition codes follow, a byte
  // each. The lifter writes %g0 as the number zero, never as a register.
  const unsigned Width = Model.Target->PointerSize;
  const uint64_t IntegerEnd = integerreg::sparc::Y + 8;
  Model.Ranges.push_back(
      {integerreg::gpr(0), IntegerEnd, 0, static_cast<uint8_t>(Width)});
  Model.Ranges.push_back(
      {integerreg::sparc::ICC, integerreg::sparc::XCC + 4,
       static_cast<uint32_t>((IntegerEnd - integerreg::gpr(0)) / Width), 1});
  Model.MatchJumpTable = matchSPARCJumpTable;
  // An annulled branch is lifted as a jump over its delay slot where it is
  // not taken.
  Model.GuardsInstructions = true;
  // A call of GCC's get-PC helper adds the address of the call to the
  // register that finds the global offset table.
  Model.ReturnsCallAddress = [](const BinaryImage &Image, va_t Target,
                                uint64_t &Register) {
    const std::optional<unsigned> Number =
        sparcGetPcThunkRegister(Image, Target);
    if (!Number)
      return false;
    Register = integerreg::gpr(*Number);
    return true;
  };
  Model.CallAddressAdds = true;
  Model.CallAddressLink = Model.Target->LinkRegister;
  Model.bindConvention();
  if (Image.abiFormat() == BinaryFormat::ELF) {
    unsigned Within = 0;
    Model.locate(integerreg::gpr(ThreadRegister), Model.ProtectorRegister,
                 Within);
    Model.CallPreserved[Model.ProtectorRegister] = 1;
    Model.ProtectorAddress = Width == 8 ? GuardPastThread64 : GuardPastThread32;
    Model.ProtectorFailure = "__stack_chk_fail";
    // The arguments past %o5 go in words from where the call leaves the
    // stack pointer, past the window's save area: 2047 further on SPARC64,
    // whose stack pointer is biased.
    Model.listStackArgumentsByLayout();
  }
  return Model;
}

//===- RegistrationMemoryPermissions.cpp - Private accesses --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Withdraw fresh IAT facts when an ordinary access may dispatch caller code.
///
//===----------------------------------------------------------------------===//

#include "RegistrationMemoryPermissions.h"

#include "RegistrationABIPrivate.h"
#include "RegistrationFrame.h"

#include "neverd/ir/RegistrationState.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/BinaryFormat/COFF.h"

#include <cstdint>

namespace neverd::registration_abi {

bool hasResidentRegistrationData(const BinaryImage &Image,
                                 const registration_state::FrameValue &Address,
                                 bool Write, size_t &Work) {
  using namespace llvm::COFF;
  if (!Address.ImageAddress ||
      Address !=
          registration_state::FrameValue::imageAddress(*Address.ImageAddress) ||
      !chargeCalleeWork(Work, Image.Sections.size() + 1))
    return false;
  const auto *Section = Image.getSectionFor(*Address.ImageAddress);
  return Section &&
         !(Section->Type &
           (IMAGE_SCN_MEM_DISCARDABLE | IMAGE_SCN_MEM_SHARED)) &&
         (!Write || (Section->Type & IMAGE_SCN_CNT_INITIALIZED_DATA));
}

bool hasClosedOrdinaryRegistrationMemoryAccess(
    const BinaryImage &Image, const LowOp &Op,
    const registration_state::FrameTransfer &Transfer,
    uint32_t CallerArgumentBytes, size_t &Work, bool *NeedsCallerWord,
    const ExceptionAddressRange *Preserved) {
  using registration_state::FrameValue;
  using Thread = RegistrationSEHThreadAccess;
  if (Op.MemoryOrdering != NdMemoryOrdering::None) {
    if (!chargeCalleeWork(Work, 1))
      return false;
    if (Op.MemoryOrdering != NdMemoryOrdering::SequentiallyConsistent ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !((Op.Opcode == NdOp::ATOMIC_XCHG && Op.NumInputs == 2) ||
          (Op.Opcode == NdOp::ATOMIC_CMPXCHG && Op.NumInputs == 3)))
      return false;
    const auto Memory = lowMemoryOperands(Op);
    if (!Memory.Complete || Memory.AccessSize != sizeof(uint32_t))
      return false;
    const auto Address = Transfer.read(*Memory.Address);
    // The CRT startup lock is an aligned word in private writable storage.
    // Its exchange still takes effect and the previous word remains unknown.
    return Address.ImageAddress &&
           *Address.ImageAddress % sizeof(uint32_t) == 0 &&
           hasResidentRegistrationData(Image, Address, true, Work) &&
           hasSEHCallbackImageMemory(Image, *Address.ImageAddress,
                                     Memory.AccessSize, true, Work, Preserved);
  }
  const bool Write = Op.Opcode == NdOp::STORE;
  if ((Write ? Op.NumInputs != 2 || Op.Output.Size
             : Op.Opcode != NdOp::LOAD || Op.NumInputs != 1) ||
      !chargeCalleeWork(Work, 1))
    return false;
  const auto Memory = lowMemoryOperands(Op);
  if (!Memory.Complete || !Memory.Address || bool(Memory.StoredValue) != Write)
    return false;
  const auto Width = Memory.AccessSize;
  const auto Address = Transfer.read(*Memory.Address);
  if (Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS)
    // The exact chain word and modeled thread fields belong to the current
    // Win32 TEB. Other segmented addresses retain no image-disjoint premise.
    return Width == Thread::WordBytes &&
           Thread::isAddressWidth(Memory.Address->Size) && Address.Constant &&
           Address == FrameValue::constant(*Address.Constant) &&
           (*Address.Constant == 0 ||
            (!Write && (*Address.Constant == Thread::SelfOffset ||
                        *Address.Constant == Thread::StackBaseOffset)));
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const auto SP = Transfer.read(NdVar::reg(x86reg::RSP, sizeof(uint32_t)));
  if (Address.Offset && Address == FrameValue::frame(*Address.Offset) &&
      SP.Offset && SP == FrameValue::frame(*SP.Offset)) {
    if (*Address.Offset < *SP.Offset)
      return false;
    // Uniform near returns declare the callee-popped extent above the PC.
    const int64_t End = int64_t(*Address.Offset) + Width;
    if (End <= int64_t(sizeof(uint32_t)) + CallerArgumentBytes)
      return true;
    if (NeedsCallerWord && !Write && End <= 2 * int64_t(sizeof(uint32_t)))
      *NeedsCallerWord = true;
    return false;
  }
  if (Address.ThreadAddress)
    return !Write &&
           Address == FrameValue::threadBlock(*Address.ThreadAddress) &&
           Width == Thread::WordBytes &&
           Thread::isAddressWidth(Memory.Address->Size) &&
           Address.ThreadAddress->Offset == Thread::StackBaseOffset;
  const auto VA = Address.preferredAddress();
  return VA &&
         hasSEHCallbackImageMemory(Image, *VA, Width, Write, Work, Preserved);
}

bool preservesOrdinaryRegistrationBindings(
    const BinaryImage &Image, const LowOp &Op,
    const registration_state::FrameTransfer &Transfer,
    uint32_t CallerArgumentBytes, size_t &Work, bool *NeedsCallerWord,
    const ExceptionAddressRange *Preserved) {
  using registration_state::FrameValue;
  if (!chargeCalleeWork(Work, 1))
    return false;
  if (Op.MemoryOrdering != NdMemoryOrdering::None)
    return hasClosedOrdinaryRegistrationMemoryAccess(
        Image, Op, Transfer, CallerArgumentBytes, Work, NeedsCallerWord,
        Preserved);
  if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
    const auto Memory = lowMemoryOperands(Op);
    if (!Memory.Complete || !Memory.Address ||
        Memory.AccessSize > sizeof(uint32_t))
      return false;
    if (Op.Opcode == NdOp::STORE) {
      const auto Address = Transfer.read(*Memory.Address);
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      if (Address.Offset && Address == FrameValue::frame(*Address.Offset)) {
        // A store into the caller's return PC could dispatch arbitrary code.
        if (int64_t(*Address.Offset) + Memory.AccessSize > 0)
          return false;
      } else if (!hasResidentRegistrationData(Image, Address, true, Work)) {
        return false;
      }
    }
    return hasClosedOrdinaryRegistrationMemoryAccess(
        Image, Op, Transfer, CallerArgumentBytes, Work, NeedsCallerWord,
        Preserved);
  }
  return hasClosedRegistrationIntegerEffect(Op);
}

} // namespace neverd::registration_abi

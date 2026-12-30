//===- ConstantSlotCalls.h - Calls through constant pointers ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Make a call through a pointer no run changes the direct call it is.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_CONSTANTSLOTCALLS_H
#define NEVERD_LIB_IR_LOW_CONSTANTSLOTCALLS_H

namespace neverd {
struct BinaryImage;
struct LowFunc;

/// Make each indirect call of \p Func through a slot of \p Img that always
/// holds one of its functions (constantCodeSlotTarget) a direct call of that
/// function: `mov rax, [slot]; call rax` where the
/// register was loaded in the call's block or the chain of single
/// predecessors above it, with no call between (loadedCallSlot).  CFG
/// construction does this before anything reads the call, so the register
/// summaries, the return contracts and the conversion to MedIR all see the
/// callee and pass and return what it does.
void callConstantSlotsDirectly(const BinaryImage &Img, LowFunc &Func);

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_CONSTANTSLOTCALLS_H

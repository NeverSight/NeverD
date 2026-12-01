//===- DarwinThreadLocalCalls.h - Darwin thread-local accesses -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read the address of a Darwin thread-local variable where code calls the
/// thunk of its descriptor.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_MACHO_DARWINTHREADLOCALCALLS_H
#define NEVERD_LIB_IR_LOW_MACHO_DARWINTHREADLOCALCALLS_H

namespace neverd {
struct BinaryImage;
struct LowFunc;

/// Make each call of \p Func through the thunk of one of \p Img's
/// thread-local variable descriptors (isDarwinThreadLocalThunkSlot) the
/// address that thunk returns (Intrinsic::DarwinThreadLocalAddress): an
/// operation that reads the first argument register and writes only the
/// call's integer result.  Code reaches a variable so: `lea rdi, [desc];
/// call [rdi]` on x86-64, `adrp x0; add x0; ldr x8, [x0]; blr x8` on arm64.
/// The thunk, `tlv_get_addr` once dyld has loaded the image, keeps every
/// other register, so the values a caller holds across it survive and a
/// later call's arguments may be set up before it.  CFG construction does
/// this before anything reads the call, so the no-return proof, the register
/// summaries and the conversion to MedIR all see the same operation.  A call
/// is rewritten only where the word it calls is loaded, in its own block,
/// from a descriptor's thunk, and the first argument register holds that
/// descriptor's address there, written whole with no call between; any other
/// call keeps the ordinary contract.
void liftDarwinThreadLocalCalls(const BinaryImage &Img, LowFunc &Func);

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_MACHO_DARWINTHREADLOCALCALLS_H

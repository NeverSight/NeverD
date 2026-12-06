//===- AArch64ShadowCallStack.h - Physical shadow stack ----------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_AARCH64_AARCH64SHADOWCALLSTACK_H
#define NEVERD_IR_INTRINSICS_AARCH64_AARCH64SHADOWCALLSTACK_H

#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"

namespace neverd {

constexpr Intrinsic aarch64ShadowCallStackAccess(uint32_t Word) {
  switch (Word) {
  case 0xf800865e: // str x30, [x18], #8
    return Intrinsic::A64_ShadowCallStackPush;
  case 0xf85f8e5e: // ldr x30, [x18, #-8]!
    return Intrinsic::A64_ShadowCallStackPop;
  default:
    return Intrinsic::None;
  }
}

constexpr bool isAArch64ShadowCallStackAccess(Intrinsic Id) {
  return Id == Intrinsic::A64_ShadowCallStackPush ||
         Id == Intrinsic::A64_ShadowCallStackPop;
}

/// Shadow Call Stack code reserves x18. Keep its memory access and update in
/// the same native instruction, which publishes the new cursor to callees.
inline std::string aarch64ShadowCallStackAssembly(Intrinsic Id,
                                                  llvm::StringRef Value) {
  if (Id == Intrinsic::A64_ShadowCallStackPush)
    return (llvm::Twine("str ") + Value + ", [x18], #8").str();
  return (llvm::Twine("ldr ") + Value + ", [x18, #-8]!").str();
}

} // namespace neverd

#endif // NEVERD_IR_INTRINSICS_AARCH64_AARCH64SHADOWCALLSTACK_H

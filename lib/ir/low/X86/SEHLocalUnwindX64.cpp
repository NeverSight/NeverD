//===- SEHLocalUnwindX64.cpp - x64 local unwind convention ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Windows x64 `_local_unwind(TargetFrame, TargetIp)` takes the frame as its
/// EstablisherFrame: for a function without a frame register, the stack
/// pointer its prologue leaves for the body, which the runtime also passes
/// the function's filters and termination handlers.  A callee may write its
/// caller's home area, one slot per register argument above the stack
/// pointer at the call, and `__C_specific_handler` matches a scope by the
/// return address of the call into the runtime.  `__GSHandlerCheckCommon`
/// finds the GS cookie at the EstablisherFrame plus the GS data's offset and
/// unmasks it with the EstablisherFrame, a frame register being refused here.
/// The routine unwinds through
/// `RtlUnwind(TargetFrame, TargetIp, NULL, 0)` (vcruntime140's
/// `xor r9d, r9d` before the call), which resumes with that last argument,
/// zero, in RAX.
///
//===----------------------------------------------------------------------===//

#include "../SEHLocalUnwindProtocolDetail.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <cstdint>
#include <iterator>

namespace neverd::seh_local_unwind {

namespace {

/// The routine a Windows x64 local unwind calls, `_local_unwind`.
constexpr llvm::StringLiteral kRoutine("local_unwind");

} // namespace

llvm::Expected<SEHLocalUnwindConvention> x64Convention(const LowFunc &Function,
                                                       const TargetRegInfo &TRI,
                                                       size_t &WorkRemaining) {
  auto Bytes = proveLowSEHFixedFrame(Function, TRI, WorkRemaining);
  if (!Bytes)
    return Bytes.takeError();
  SEHLocalUnwindConvention Convention;
  Convention.Routine = kRoutine;
  Convention.BodySP = -static_cast<int64_t>(*Bytes);
  Convention.TargetFrame = Convention.BodySP;
  Convention.HandlerFrame = Convention.BodySP;
  // No frame register: the cookie sits at, and is masked with, the
  // EstablisherFrame.
  Convention.GSCookieFrame = Convention.HandlerFrame;
  Convention.CalleeHomeBytes =
      static_cast<uint64_t>(TRI.Win64ParamRegs.size()) * TRI.PointerSize;
  Convention.ControlPcIsReturnAddress = true;
  Convention.ResumeReturnValue = 0;
  return Convention;
}

llvm::StringRef x64OwnUnwindRoutine(const BinaryImage &Image, va_t Address) {
  // mov [rsp+10h], rdx; mov [rsp+8], rcx; sub rsp, 28h; xor r9d, r9d;
  // xor r8d, r8d; mov rdx, [rsp+38h]; mov rcx, [rsp+30h]
  static constexpr uint8_t Arguments[] = {
      0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4c, 0x24, 0x08,
      0x48, 0x83, 0xec, 0x28, 0x45, 0x33, 0xc9, 0x45, 0x33, 0xc0,
      0x48, 0x8b, 0x54, 0x24, 0x38, 0x48, 0x8b, 0x4c, 0x24, 0x30};
  // call RtlUnwind, or call [rip+disp32] through its import slot
  constexpr size_t CallBytes = 6;
  constexpr size_t Bytes = sizeof(Arguments) + CallBytes;
  const uint8_t *Code = Image.readVA(Address, Bytes);
  if (!Code || !std::equal(std::begin(Arguments), std::end(Arguments), Code) ||
      !Image.isCodeRange(Address, Bytes))
    return {};
  const uint8_t *Call = Code + sizeof(Arguments);
  const va_t CallAddr = Address + sizeof(Arguments);
  constexpr llvm::StringLiteral Unwinder("RtlUnwind");
  bool Unwinds = false;
  if (const auto Direct = decodeDirectBranch(
          Image.Arch, Image.Mode, Call, CallBytes, CallAddr, {.Calls = true})) {
    const std::optional<va_t> Target = Direct->target();
    Unwinds = Target && entersSystemUnwinder(Image, *Target, Unwinder);
  } else if (Call[0] == 0xff && Call[1] == 0x15) {
    const va_t Slot =
        CallAddr + CallBytes + static_cast<int64_t>(readLE<int32_t>(Call + 2));
    Unwinds = isSystemUnwinder(importInSlot(Image, Slot), Unwinder);
  }
  return Unwinds ? llvm::StringRef(kRoutine) : llvm::StringRef();
}

} // namespace neverd::seh_local_unwind

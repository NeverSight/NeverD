//===- RegistrationCRTFrame.h - Checked PE32 CRT frame effects --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Declares checked PE32 CRT frame effects.

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONCRTFRAME_H
#define NEVERD_IR_LOW_X86_REGISTRATIONCRTFRAME_H

#include "neverd/loader/ExceptionCommon.h"

#include <optional>
#include <set>
#include <vector>

namespace neverd {
struct BinaryImage;
struct Import;
struct LowBlock;
struct LowOp;
struct RegistrationStandardStream;
namespace registration_state {
struct FrameState;
enum class KernelStartupCall {
  Identifier,
  Clock,
  SetExceptionFilter,
  InitializeSList,
  ProcessorFeature
};
std::optional<KernelStartupCall> kernelStartupCall(const Import &Imported);
/// Check a Win32 startup call's output storage, filter or feature selector.
/// The caller owns the live binding and private outgoing argument word.
bool hasBindingPreservingKernelArgument(
    const BinaryImage &Image, const LowBlock &Block, const LowOp &Op, va_t Slot,
    const FrameState &Frame, size_t &Work,
    const ExceptionAddressRange *Preserved = nullptr);
/// Authenticate the physical PE32 call and any immediate import veneer.
/// The caller owns the current slot binding and the provider's effects.
std::optional<va_t> checkedCRTCallSlot(const BinaryImage &Image,
                                       const LowOp &Op, size_t &Work);
/// The standard stream selected by this physical UCRT call and its push.
/// The caller supplies the live import binding and outgoing argument storage.
std::optional<uint32_t> checkedCRTStreamIndex(const BinaryImage &Image,
                                              const LowBlock &Block,
                                              const LowOp &Op, va_t Slot,
                                              size_t &Work);
/// Check the current CRT argument, including output storage for an exit table.
/// The caller supplies the current binding and the private outgoing stack word.
/// A verified stream lookup also identifies the FILE returned by the CRT.
bool hasBindingPreservingCRTArgument(
    const BinaryImage &Image, const LowBlock &Block, const LowOp &Op, va_t Slot,
    size_t &Work, std::optional<RegistrationStandardStream> *Stream = nullptr,
    const ExceptionAddressRange *Preserved = nullptr);
/// Ordered possible no-argument callbacks of this original CRT invocation.
/// The caller supplies a current import binding and owns each callee's effects.
struct CRTInitializerTable {
  ExceptionAddressRange Range;
  std::vector<va_t> Targets;
};
std::optional<CRTInitializerTable>
checkedCRTInitializerTable(const BinaryImage &Image, const LowBlock &Block,
                           const LowOp &Op, va_t Slot, size_t &Work);
/// Includes the live walker slot and every callback dependency for preserving
/// the specified data on ordinary return from this physical initializer table.
struct CRTInitializerBindings {
  ExceptionAddressRange Table;
  std::set<va_t> RequiredImports;
};
std::optional<CRTInitializerBindings> checkedCRTInitializerDataImports(
    const BinaryImage &Image, const LowBlock &Block, const LowOp &Op, va_t Slot,
    const ExceptionAddressRange &Range, size_t &Work);
bool isCheckedControlFPSlot(const BinaryImage &Image, va_t Slot);
bool isCheckedControlFPCall(const BinaryImage &Image, const LowOp &Op,
                            size_t &Work);
} // namespace registration_state
} // namespace neverd

#endif

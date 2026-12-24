//===- MedSetjmpFrame.cpp - The frame setjmp saves -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedSetjmpFrame.h"

#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include <optional>

namespace neverd {
namespace {

/// The EstablisherFrame of the function at \p Entry, relative to its entry
/// stack pointer, by its unwind tables.
std::optional<int64_t> establisherFrameOffset(const BinaryImage &Image,
                                              va_t Entry) {
  const auto *EH = Image.ExceptionMetadata.findFunctionEntry(Entry);
  if (!EH || EH->Kind != RuntimeFunctionKind::Primary ||
      EH->ParseStatus != ExceptionParseStatus::Complete)
    return std::nullopt;
  switch (Image.Arch) {
  case Arch::X64: {
    auto Frame = decodeX64UnwindFrame(*EH, /*AllowFrameRegister=*/true);
    if (!Frame) {
      llvm::consumeError(Frame.takeError());
      return std::nullopt;
    }
    return -static_cast<int64_t>(Frame->EstablisherBytes);
  }
  case Arch::ARM:
  case Arch::AArch64:
    // The unwinder names a frame by the stack pointer the function was
    // entered with.
    return 0;
  default:
    return std::nullopt;
  }
}

} // namespace

bool passesEstablisherFrame(const BinaryImage &Image, const MedFunc &Func,
                            const MedOp &Call, const MedVar &Frame) {
  if (!Image.isCOFF() || Call.Opcode != NdOp::CALL || !Call.NumInputs ||
      !Call.Inputs[0].isConst() || Frame.isConst() ||
      !isLowSEHFrameCapture(Image, Call.Inputs[0].ConstVal))
    return false;
  const auto Establisher = establisherFrameOffset(Image, Func.Entry);
  return Establisher &&
         entryStackOffset(Func, Frame, Image.Arch, Image.abiFormat(),
                          Func.EntryKind) == Establisher;
}

llvm::StringRef establisherFrameBuiltin(Arch TheArch) {
  switch (TheArch) {
  case Arch::X64:
    return "__builtin_frame_address";
  case Arch::ARM:
  case Arch::AArch64:
    return "__builtin_sponentry";
  default:
    return {};
  }
}

} // namespace neverd

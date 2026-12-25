//===- X64UnwindFrame.h - Windows x64 fixed frames ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// The fixed frame a Windows x64 function's unwind codes record.

#ifndef NEVERD_LOADER_COFF_X64UNWINDFRAME_H
#define NEVERD_LOADER_COFF_X64UNWINDFRAME_H

#include "neverd/loader/ExceptionFunction.h"

#include "llvm/Support/Error.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

/// What the unwind codes of a Windows x64 function say about its frame,
/// relative to the stack pointer the function is entered with.
struct X64UnwindFrame {
  /// How far below the entry stack pointer the EstablisherFrame lies: the
  /// allocations the codes record or, with a frame register, those made
  /// before UWOP_SET_FPREG.  RtlVirtualUnwind computes this frame for the
  /// function and passes it to the function's handlers.
  uint64_t EstablisherBytes = 0;
  /// Every allocation the codes record.
  uint64_t AllocatedBytes = 0;
  /// The allocations, each by the prologue offset the codes give the
  /// instruction that makes it: the end of that instruction.
  std::map<uint32_t, uint64_t> Adjustments;
  /// The frame register, numbered as the codes number it, and the end of the
  /// prologue instruction that sets it.
  std::optional<uint16_t> FrameRegister;
  uint32_t SetFramePointerOffset = 0;
  /// Where the prologue keeps nonvolatile registers, pushed or saved, as byte
  /// ranges [first, second) relative to the entry stack pointer.
  std::vector<std::pair<int64_t, int64_t>> SavedRegisterSlots;
};

/// Reads the fixed frame of \p EH from its unwind codes: complete version 1
/// or 2 codes of a primary entry that is not chained and carries no flags
/// besides its handlers, whose operations each move the stack pointer by a
/// fixed amount, keep a register in a fixed slot or set the frame register,
/// and come in prologue order.  \p AllowFrameRegister admits a frame
/// register.  Each operation costs one unit of \p WorkRemaining when one is
/// given; running out refuses.
llvm::Expected<X64UnwindFrame>
decodeX64UnwindFrame(const ExceptionFunction &EH, bool AllowFrameRegister,
                     size_t *WorkRemaining = nullptr);

/// The interrupted PC belongs to this machine frame. With a proven live frame
/// register its eight-byte slot has a fixed displacement from that register.
struct X64UnwindMachineFrame {
  bool HasErrorCode = false;
  std::optional<int64_t> FrameRegisterDisplacement;
};

std::optional<X64UnwindMachineFrame>
x64UnwindMachineFrameAt(const ExceptionFunction &EH, va_t PC);

/// What the processor pushes for an exception: RIP, CS, RFLAGS, RSP and SS,
/// each in a word of its own, and below them the error code of some.
inline constexpr uint32_t kX64MachineFrameBytes = 5 * sizeof(uint64_t);
inline constexpr uint32_t kX64ErrorCodeBytes = sizeof(uint64_t);

/// The machine frame a function's record says lies above the stack pointer it
/// is entered with, where a call would leave a return address and the home
/// slots of four registers.
struct X64EntryMachineFrame {
  /// The bytes from that stack pointer to the end of the frame: what a stub
  /// pushed before it jumped here, the error code where the exception has
  /// one, then RIP, CS, RFLAGS, RSP and SS.
  uint32_t Bytes = 0;
  /// Those a stub pushed: zero where the processor enters the function.
  uint32_t StubBytes = 0;
  bool HasErrorCode = false;
  /// The code offset the record puts UWOP_PUSH_MACHFRAME at. Past zero, the
  /// frame was there at the entry only if no instruction before that offset
  /// moves the stack pointer: a trap that first corrects the saved RIP
  /// declares it late (`sub qword [rsp], 2`), and a system service stub that
  /// builds the frame itself declares it after its pushes.
  uint32_t DeclaredAt = 0;
};

/// That frame as the record of \p EH has it: UWOP_PUSH_MACHFRAME is the first
/// operation, and each other one is a later instruction's or, where the frame
/// is declared before the first instruction, a stub's.
std::optional<X64EntryMachineFrame>
x64EntryMachineFrame(const ExceptionFunction &EH);

/// Whether the processor enters the function of \p EH below a machine frame
/// with an error code: an exception such as a page fault, whose record begins
/// with UWOP_PUSH_MACHFRAME 1 and nothing else before the first instruction.
/// The processor aligned the stack before it pushed the frame's six words, so
/// the stack pointer at the entry is 16-byte aligned and addresses the error
/// code, not a return address.
bool x64EntersBelowAnErrorCode(const ExceptionFunction &EH);

} // namespace neverd

#endif // NEVERD_LOADER_COFF_X64UNWINDFRAME_H

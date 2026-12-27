//===- X64HandlerArguments.h - Stack arguments of handlers -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the code a Windows x64 function's exceptions enter does with the
/// arguments the function's caller left on the stack.
///
/// The runtime enters a filter, a termination handler, a catch block and an
/// unwind action with the function's frame in RDX.  MSVC's code reads and
/// writes a parameter through it where the caller put it:
///   mov [rsp+10h], rdx; push rbp; sub rsp, 20h; mov rbp, rdx
///   mov ecx, [rbp+60h]; ...; add [rbp+68h], eax
/// The function itself may name neither word, or read one later that such code
/// has changed.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_X64HANDLERARGUMENTS_H
#define NEVERD_IR_LOW_X86_X64HANDLERARGUMENTS_H

#include "neverd/ir/low/CallRegisterBody.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <optional>
#include <set>

namespace neverd {

struct BinaryImage;
struct ExceptionFunction;
namespace libc {
class StackProbeIndex;
}

/// Words of a function's stack arguments, each by its distance above the stack
/// pointer the function is entered with.
struct X64HandlerArguments {
  /// Those its handlers read.
  std::set<int64_t> Read;
  /// Those they write, or hand the address of to code that may.
  std::set<int64_t> Written;
  bool operator==(const X64HandlerArguments &) const = default;
};

/// What the handlers of \p EH do with the stack arguments of its function,
/// where every one of them can be followed.  \p VisitBody calls its visitor
/// with the body of the function at an address, where the image has one.
/// \p StackProbes is \p Img's index, where the caller has one.
std::optional<X64HandlerArguments> x64HandlerArguments(
    const BinaryImage &Img, const ExceptionFunction &EH,
    llvm::function_ref<void(va_t,
                            llvm::function_ref<void(CallRegisterBodyView)>)>
        VisitBody,
    const libc::StackProbeIndex *StackProbes = nullptr);

} // namespace neverd

#endif // NEVERD_IR_LOW_X86_X64HANDLERARGUMENTS_H

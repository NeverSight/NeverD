//===- GoWrapperHandOff.h - A Go wrapper's recover() hand-off ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Go's assembler gives each compiler wrapper of Go 1.25 and earlier a
/// prologue that hands a running panic's recover() to the function the
/// wrapper calls (cmd/internal/obj, WRAPPER): it moves the panic's argument
/// pointer, which runtime.gorecover compares with its caller's, to the
/// wrapper's own frame. Translated C states that hand-off through the
/// support library (neverd_go_wrap) instead, whose state the runtime's panic
/// record is none of.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_GOWRAPPERHANDOFF_H
#define NEVERD_LIB_IR_MED_LOWER_GOWRAPPERHANDOFF_H

#include <cstdint>

namespace neverd {
struct MedFunc;

/// Make \p Func, a compiler wrapper not yet in SSA form, run as it does where
/// no panic is running: its prologue reads the goroutine's panic, the word
/// \p PanicOffset past the goroutine the register \p Goroutine holds, and
/// where one is running compares the panic's argument pointer with the
/// wrapper's frame and moves it:
///
///     if g._panic != nil && g._panic.argp == FP {
///         g._panic.argp = bottom-of-frame
///     }
///
/// The panic reads as nil, the block that tests it branches straight to the
/// body, and the blocks that compare and move the argument pointer, which
/// only that block enters and which store nothing but the pointer, are
/// emptied for simplifyCfg to drop. False, leaving \p Func as it was, where
/// no block tests the goroutine's panic so.
bool elideGoWrapperPanicHandOff(MedFunc &Func, uint64_t Goroutine,
                                uint64_t PanicOffset);
} // namespace neverd

#endif // NEVERD_LIB_IR_MED_LOWER_GOWRAPPERHANDOFF_H

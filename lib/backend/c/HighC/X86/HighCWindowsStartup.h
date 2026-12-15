//===- HighCWindowsStartup.h - Windows CRT entry captures ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Distinguish a physical input to the CRT entry from a register supplied
/// by the exception runtime at a callback within a parent.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_HIGHC_X86_HIGHCWINDOWSSTARTUP_H
#define NEVERD_LIB_BACKEND_C_HIGHC_X86_HIGHCWINDOWSSTARTUP_H

#include "../../X86/WindowsStartup.h"

#include "neverd/ir/high/HighIR.h"

namespace neverd::c_stub {
inline bool isStartupCapture(Arch A, const HighFunc &Func, const HighExpr &E) {
  return E.Kind == ExprKind::EntryRegister && E.EntryVA == Func.Entry &&
         E.EntryFunctionVA == E.EntryVA && E.Var.Kind == MedVar::Reg &&
         E.Var.SSAVer == 0 && E.Operands.empty() && E.Type &&
         E.Type->Size == E.Var.Size &&
         isWindowsStartupInput(A, E.Var.RegOff, E.Var.Size);
}
} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_HIGHC_X86_HIGHCWINDOWSSTARTUP_H

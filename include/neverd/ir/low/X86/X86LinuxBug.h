//===- X86LinuxBug.h - Linked Linux x86 bug records ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_X86LINUXBUG_H
#define NEVERD_IR_LOW_X86_X86LINUXBUG_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>

namespace neverd {

/// The loader already proved uniqueness and validated the linked UD2.
/// A patch to either the site or its table record invalidates that proof.
inline const X86LinuxBugEntry *
x86LinuxBugAt(const BinaryImage &Image, va_t Site,
              llvm::ArrayRef<X86LinuxBugEntry> Entries) {
  const auto It =
      std::lower_bound(Entries.begin(), Entries.end(), Site,
                       [](const auto &E, va_t VA) { return E.Site < VA; });
  if (It == Entries.end() || It->Site != Site ||
      Image.hasBytePatchIn(Site, 2) ||
      Image.hasBytePatchIn(It->Record, It->File == InvalidVA ? 8 : 12))
    return nullptr;
  return It;
}

} // namespace neverd

#endif // NEVERD_IR_LOW_X86_X86LINUXBUG_H

//===- DataSectionRun.h - Data an executable segment holds ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which sections of an image hold instructions, and the run of sections
/// that hold none around an address: the data an executable segment keeps
/// beside its code, as Mach-O's __TEXT keeps __const, __cstring and Go's
/// __gopclntab after __text, or an ELF text segment its .rodata.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_DATASECTIONRUN_H
#define NEVERD_LOADER_DATASECTIONRUN_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/MachO.h"

#include <utility>
#include <vector>

namespace neverd {

/// Whether \p Sec of \p Image holds instructions: a Mach-O section whose
/// attributes say so (S_ATTR_PURE_INSTRUCTIONS, S_ATTR_SOME_INSTRUCTIONS), as
/// a linked image's sections take their segment's protection, so that
/// __TEXT's __const reads as executable; another format's executable section.
inline bool sectionHoldsInstructions(const BinaryImage &Image,
                                     const Section &Sec) {
  if (Image.isMachO())
    return (Sec.Type & (llvm::MachO::S_ATTR_PURE_INSTRUCTIONS |
                        llvm::MachO::S_ATTR_SOME_INSTRUCTIONS)) != 0;
  return Sec.isExecutable();
}

/// The run of sections of \p Image around \p Addr that hold no instructions,
/// within the segment that holds \p Addr, as [Begin, End). The bytes between
/// two of its sections are their alignment's. {0, 0} where \p Addr lies in
/// no such section.
inline std::pair<va_t, va_t> dataSectionRunAt(const BinaryImage &Image,
                                              va_t Addr) {
  const Segment *Seg = Image.getSegmentFor(Addr);
  const Section *At = Image.getSectionFor(Addr);
  if (!Seg || !At || !At->Size || sectionHoldsInstructions(Image, *At))
    return {0, 0};
  std::vector<const Section *> Owned;
  for (const Section &Sec : Image.Sections)
    if (Sec.isReadable() && Sec.Size && Sec.VA >= Seg->VA &&
        Sec.Size <= Seg->Size && Sec.VA - Seg->VA <= Seg->Size - Sec.Size)
      Owned.push_back(&Sec);
  llvm::sort(Owned,
             [](const Section *A, const Section *B) { return A->VA < B->VA; });
  const auto Here = llvm::find(Owned, At);
  if (Here == Owned.end())
    return {0, 0};
  size_t First = static_cast<size_t>(Here - Owned.begin()), Last = First;
  while (First > 0 && !sectionHoldsInstructions(Image, *Owned[First - 1]) &&
         Owned[First - 1]->VA + Owned[First - 1]->Size <= Owned[First]->VA)
    --First;
  while (Last + 1 < Owned.size() &&
         !sectionHoldsInstructions(Image, *Owned[Last + 1]) &&
         Owned[Last]->VA + Owned[Last]->Size <= Owned[Last + 1]->VA)
    ++Last;
  return {Owned[First]->VA, Owned[Last]->VA + Owned[Last]->Size};
}

} // namespace neverd

#endif // NEVERD_LOADER_DATASECTIONRUN_H

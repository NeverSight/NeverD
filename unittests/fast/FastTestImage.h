//===- FastTestImage.h - Images for the fast route's tests ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast decompile tests of every architecture share: mapping
/// hand-assembled bytes as a loader records a mapped file, running the
/// route, and cutting one function out of its text.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_FAST_FASTTESTIMAGE_H
#define NEVERD_UNITTESTS_FAST_FASTTESTIMAGE_H

#include "gtest/gtest.h"

#include "neverd/fast/FastDecompile.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
namespace fasttest {

/// Give the fixture the section attributes the loader of that format records.
inline void setFormat(BinaryImage &Image, BinaryFormat Format) {
  Image.Format = Format;
  if (Format == BinaryFormat::MachO)
    for (auto &Section : Image.Sections)
      if (Section.isExecutable())
        Section.Type |= llvm::MachO::S_ATTR_SOME_INSTRUCTIONS;
}

/// Maps [\p Begin, \p End) at \p VA as a segment of \p Image with the
/// section that fills it: a table is read only from memory with such an
/// owner.
inline void mapBytes(BinaryImage &Image, const char *Name, va_t VA,
                     SegmentFlags Flags, const uint8_t *Begin,
                     const uint8_t *End) {
  Segment Seg;
  Seg.Name = Name;
  Seg.VA = VA;
  Seg.Flags = Flags;
  Seg.Data.assign(Begin, End);
  Seg.Size = Seg.FileSz = Seg.Data.size();
  Seg.FileOff = VA - Image.Base;
  Image.Segments.push_back(Seg);
  Section Sec;
  Sec.Name = Name;
  Sec.VA = VA;
  Sec.Size = Sec.FileSz = Seg.Size;
  Sec.FileOff = Seg.FileOff;
  Sec.Flags = Flags;
  Image.Sections.push_back(Sec);
}

/// Binds the slot at \p Slot to the import \p Name.
inline void bindImport(BinaryImage &Image, const char *Name, va_t Slot) {
  Import Bound;
  Bound.Module = "libc.so.6";
  Bound.Name = Name;
  Bound.IATAddr = Slot;
  Image.Imports.push_back(Bound);
}

/// The text the route writes for \p Functions of \p Image.
inline std::string
decompile(const BinaryImage &Image,
          const std::vector<std::pair<va_t, std::string>> &Functions,
          fast::FastDecompileStats *Stats = nullptr) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure = fast::fastDecompile(Image, Functions, OS, Stats);
  EXPECT_FALSE(static_cast<bool>(Failure));
  llvm::consumeError(std::move(Failure));
  // The writer marks the addresses of stack objects until it knows how each
  // is declared: no mark stays in the text.
  EXPECT_EQ(Text.find('\1'), std::string::npos) << Text;
  return Text;
}

/// The text of the function \p Name: from its heading, which starts a line
/// with the type the function returns, to its closing brace.
inline std::string functionText(const std::string &Text,
                                const std::string &Name) {
  const std::string Called = " " + Name + "(";
  for (size_t At = Text.find(Called); At != std::string::npos;
       At = Text.find(Called, At + 1)) {
    const size_t Line = Text.rfind('\n', At);
    const size_t Start = Line == std::string::npos ? 0 : Line + 1;
    // Only the words of a type stand before the name, from the first
    // column: a call in a statement is indented.
    if (Text[Start] == ' ' ||
        Text.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_ ",
                               Start) < At)
      continue;
    const size_t End = Text.find("\n}\n", Start);
    return Text.substr(Start, End == std::string::npos ? End : End - Start + 3);
  }
  return {};
}

/// Whether \p Text names a slot of a function's own frame: `local_14`, or
/// `var_C` and `var_s0` where the function keeps a frame pointer.
inline bool namesFrameSlot(const std::string &Text) {
  return Text.find("local_") != std::string::npos ||
         Text.find("var_") != std::string::npos;
}

} // namespace fasttest
} // namespace neverd

#endif // NEVERD_UNITTESTS_FAST_FASTTESTIMAGE_H

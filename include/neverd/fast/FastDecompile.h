//===- FastDecompile.h - Fast whole-image pseudocode ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route: whole-image pseudocode from one pass over each
/// function's lifted instructions. It shares the loader, the function
/// detector, the decoder and the lifters with the default pipeline and
/// nothing after them. Its text is for reading: it is not recompilable, and
/// no patch can be made from it. A function the route cannot render whole is
/// left out with a note that says why; nothing is guessed in its place.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_FAST_FASTDECOMPILE_H
#define NEVERD_FAST_FASTDECOMPILE_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace neverd {

struct BinaryImage;

namespace fast {

struct FastDecompileStats {
  /// Functions asked for, and those left out with a note.
  size_t Functions = 0;
  size_t LeftOut = 0;
  /// Instructions decoded and operations lifted in the functions kept.
  uint64_t Instructions = 0;
  uint64_t Operations = 0;
};

/// Why the route does not take \p Image, or nothing when it does.
std::optional<std::string> fastDecompileRefusal(const BinaryImage &Image);

/// Writes the pseudocode of \p Functions, entries of \p Image with their
/// names, to \p OS in address order. The text is the same for any number of
/// worker threads.
llvm::Error
fastDecompile(const BinaryImage &Image,
              llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
              llvm::raw_ostream &OS, FastDecompileStats *Stats = nullptr);

} // namespace fast
} // namespace neverd

#endif // NEVERD_FAST_FASTDECOMPILE_H

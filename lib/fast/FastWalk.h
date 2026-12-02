//===- FastWalk.h - The fast route's walk, for checking --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Writes what the fast decompile route found each function to be made of,
/// for comparison with what another builder finds: its instructions and
/// where each one leads. A value check cannot see a wrong walk, because it
/// evaluates the blocks the walk produced.
///
/// One line for each fact, addresses in hexadecimal:
///
///   F <entry>                           a function, followed by its lines
///   E <address>                         where unwinding enters it
///   A <constant>                        a constant it was taken to keep in
///                                       a frame slot, or in a register
///                                       around a loop, for a computed jump
///   I <address> <how> <target> <next> <marks> [table <case>... | tail]
///   X <entry> <reason>                  a function left out
///
/// <how> is N for an instruction that runs on, J for a jump, C for a
/// conditional jump, X for a computed jump, R for a return and S for one
/// that stops. <target> is the destination an instruction names, or -.
/// <next> is the address after the instruction. <marks> holds c for a
/// call, K for a call that never returns, L for a jump that leaves the
/// function and F for an instruction that runs into the next function; -
/// when it has none.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTWALK_H
#define NEVERD_LIB_FAST_FASTWALK_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <string>
#include <utility>

namespace neverd {

struct BinaryImage;

namespace fast {

/// Reads \p Functions of \p Image as fastDecompile() does and writes the
/// walk of each to \p OS instead of its text.
llvm::Error fastWalk(const BinaryImage &Image,
                     llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                     llvm::raw_ostream &OS);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTWALK_H

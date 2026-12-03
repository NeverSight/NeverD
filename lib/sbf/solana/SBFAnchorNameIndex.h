//===- SBFAnchorNameIndex.h - Built-in Anchor names by word -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shares the built-in discriminator index between name lookup and read-only
/// data scanning.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_SOLANA_SBFANCHORNAMEINDEX_H
#define NEVERD_SBF_SOLANA_SBFANCHORNAMEINDEX_H

#include "SBFWordKey.h"

#include "llvm/ADT/DenseMap.h"

namespace neverd::sbf {

struct AnchorNameInfo;

const llvm::DenseMap<WordKey, const AnchorNameInfo *> &anchorNamesByWord();

} // namespace neverd::sbf

#endif // NEVERD_SBF_SOLANA_SBFANCHORNAMEINDEX_H

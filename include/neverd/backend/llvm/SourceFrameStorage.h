//===- SourceFrameStorage.h - C frame coordinates in LLVM IR ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Carry the source storage interval on its own allocation. A clone in
/// another function, a resized allocation or a changed entry coordinate
/// cannot use that interval.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_SOURCEFRAMESTORAGE_H
#define NEVERD_BACKEND_LLVM_SOURCEFRAMESTORAGE_H

#include "neverd/ir/SourceFrameStorage.h"

#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Metadata.h"

#include <cstdint>
#include <optional>

namespace neverd {
inline constexpr char kSourceFrameStorage[] = "neverd.source.frame.storage";

inline void writeSourceFrameStorage(llvm::AllocaInst &Frame, va_t Entry,
                                    uint64_t Base, uint64_t Bytes,
                                    SourceFrameStorage Storage) {
  auto &Context = Frame.getContext();
  const auto Word = [&](uint64_t Value) {
    return llvm::ConstantAsMetadata::get(
        llvm::ConstantInt::get(llvm::Type::getInt64Ty(Context), Value));
  };
  Frame.setMetadata(
      kSourceFrameStorage,
      llvm::MDNode::get(Context, {Word(Entry), Word(Base), Word(Bytes),
                                  Word(Storage.Depth), Word(Storage.Saved)}));
}

inline std::optional<SourceFrameStorage>
readSourceFrameStorage(const llvm::AllocaInst &Frame, va_t Entry, uint64_t Base,
                       uint64_t Bytes) {
  const auto *Node = Frame.getMetadata(kSourceFrameStorage);
  if (!Node || Node->getNumOperands() != 5)
    return std::nullopt;
  uint64_t Words[5];
  for (unsigned I = 0; I != Node->getNumOperands(); ++I) {
    const auto *Word =
        llvm::mdconst::dyn_extract<llvm::ConstantInt>(Node->getOperand(I));
    if (!Word || Word->getBitWidth() != 64)
      return std::nullopt;
    Words[I] = Word->getZExtValue();
  }
  if (Words[0] != Entry || Words[1] != Base || Words[2] != Bytes)
    return std::nullopt;
  return SourceFrameStorage{Words[3], Words[4]};
}
} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_SOURCEFRAMESTORAGE_H

//===- PDBStreamBytes.h - The bytes of a PDB's stream ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads a stream of a PDB where its blocks lie in the file. LLVM's stream
/// keeps a copy of every read that crosses blocks apart from each other in
/// an allocator it shares, so one stream serves one thread at a time; this
/// view keeps nothing, and any number of threads read one of them.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_PDBSTREAMBYTES_H
#define NEVERD_LIB_DEBUG_PDBSTREAMBYTES_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/DebugInfo/MSF/MSFCommon.h"
#include "llvm/DebugInfo/PDB/Native/PDBFile.h"
#include "llvm/Support/BinaryStreamRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace neverd::pdb_loader_detail {

class PDBStreamBytes {
public:
  /// What a read copies where the bytes do not lie together in the file.
  using Room = llvm::SmallVector<uint8_t, 0>;

  PDBStreamBytes() = default;
  /// Stream \p Index of \p File; empty when the file has none, or gives it
  /// blocks past the file's end.
  PDBStreamBytes(const llvm::pdb::PDBFile &File, uint32_t Index) {
    const llvm::msf::MSFLayout &Layout = File.getMsfLayout();
    if (!Layout.SB || Index >= Layout.StreamSizes.size() ||
        Index >= Layout.StreamMap.size())
      return;
    const uint32_t Bytes = Layout.StreamSizes[Index];
    const uint32_t BlockBytes = Layout.SB->BlockSize;
    const auto Listed = Layout.StreamMap[Index];
    if (!llvm::msf::isValidBlockSize(BlockBytes) ||
        Listed.size() < llvm::msf::bytesToBlocks(Bytes, BlockBytes))
      return;
    const llvm::BinaryStreamRef Whole = File.getMsfBuffer();
    llvm::ArrayRef<uint8_t> Content;
    if (llvm::Error Failure = Whole.readBytes(0, Whole.getLength(), Content)) {
      llvm::consumeError(std::move(Failure));
      return;
    }
    for (const uint32_t Block : Listed)
      if ((uint64_t(Block) + 1) * BlockBytes > Content.size())
        return;
    Bytes_ = Content;
    Blocks = Listed;
    BlockShift = llvm::Log2_32(BlockBytes);
    Length = Bytes;
  }

  uint32_t size() const { return Length; }

  /// From Offset to the end of the current file block or the stream,
  /// whichever comes first. The returned bytes always belong to the file.
  llvm::ArrayRef<uint8_t> blockTail(uint32_t Offset) const {
    if (Offset >= Length)
      return {};
    const uint32_t BlockBytes = uint32_t(1) << BlockShift;
    const uint32_t Within = Offset & (BlockBytes - 1);
    return Bytes_.slice(at(Offset >> BlockShift) + Within,
                        std::min(BlockBytes - Within, Length - Offset));
  }

  /// The \p Size bytes at \p Offset, where they lie in the file or copied to
  /// \p Copy; empty where the stream does not have them all.
  llvm::ArrayRef<uint8_t> read(uint32_t Offset, uint32_t Size,
                               Room &Copy) const {
    if (Offset > Length || Size > Length - Offset || Size == 0)
      return {};
    const uint32_t BlockBytes = uint32_t(1) << BlockShift;
    const uint32_t Within = Offset & (BlockBytes - 1);
    uint32_t Block = Offset >> BlockShift;
    uint64_t Together = BlockBytes - Within;
    for (uint32_t Next = Block; Together < Size && follows(Next); ++Next)
      Together += BlockBytes;
    if (Together >= Size)
      return Bytes_.slice(at(Block) + Within, Size);
    Copy.resize_for_overwrite(Size);
    uint32_t Done = 0, From = Within;
    while (Done < Size) {
      const uint32_t Part = std::min(Size - Done, BlockBytes - From);
      std::memcpy(Copy.data() + Done, Bytes_.data() + at(Block) + From, Part);
      Done += Part;
      From = 0;
      ++Block;
    }
    return Copy;
  }

private:
  uint64_t at(uint32_t Block) const {
    return uint64_t(Blocks[Block]) << BlockShift;
  }
  /// Whether the block after \p Block lies after it in the file too.
  bool follows(uint32_t Block) const {
    return Block + 1 < Blocks.size() && Blocks[Block + 1] == Blocks[Block] + 1;
  }

  llvm::ArrayRef<uint8_t> Bytes_;
  llvm::ArrayRef<llvm::support::ulittle32_t> Blocks;
  unsigned BlockShift = 0;
  uint32_t Length = 0;
};

} // namespace neverd::pdb_loader_detail

#endif // NEVERD_LIB_DEBUG_PDBSTREAMBYTES_H

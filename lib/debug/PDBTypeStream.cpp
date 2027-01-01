//===- PDBTypeStream.cpp - Type records of a PDB by index -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PDBTypeStream.h"

#include "neverd/debug/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/DebugInfo/CodeView/TypeRecordHelpers.h"
#include "llvm/DebugInfo/PDB/Native/RawConstants.h"
#include "llvm/DebugInfo/PDB/Native/RawTypes.h"
#include "llvm/DebugInfo/PDB/Native/TpiHashing.h"
#include "llvm/DebugInfo/PDB/Native/TpiStream.h"
#include "llvm/Support/BinaryStreamArray.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

// Parallel.h includes the Windows SDK for worker stacks. Its IMAGE_SYM_*
// macros must not precede LLVM's COFF declarations and inline definitions.
#include "neverd/support/Parallel.h"

#include <algorithm>
#include <cstring>
#include <utility>

using namespace neverd;
using namespace neverd::pdb_loader_detail;
using namespace llvm::codeview;
using llvm::support::endian::read16le;
using llvm::support::endian::read32le;

PDBTypeDefinitionIndex::PDBTypeDefinitionIndex(llvm::pdb::TpiStream &Stream)
    : Types(Stream) {
  const uint32_t First = Types.TypeIndexBegin();
  const uint32_t Buckets = Types.getNumHashBuckets();
  const auto Hashes = Types.getHashValues();
  if (First != TypeIndex::FirstNonSimpleIndex ||
      Types.TypeIndexEnd() <= First ||
      Hashes.size() != Types.TypeIndexEnd() - First ||
      Buckets < llvm::pdb::MinTpiHashBuckets ||
      Buckets > llvm::pdb::MaxTpiHashBuckets)
    return;

  // Prepend in reverse so each chain visits candidates in file order.
  // Read a run at a time, even when the hash stream spans disjoint blocks.
  // Publish neither table if the stream cannot account for every type.
  std::vector<uint32_t> Starts(Buckets), Links(Hashes.size());
  const auto Bytes = Hashes.getUnderlyingStream();
  constexpr size_t Run = limits::debug::kPDBSignatureRunRecords;
  for (size_t End = Links.size(); End;) {
    const size_t Begin = (End - 1) / Run * Run;
    llvm::ArrayRef<uint8_t> Part;
    if (auto Err = Bytes.readBytes(Begin * sizeof(uint32_t),
                                   (End - Begin) * sizeof(uint32_t), Part)) {
      llvm::consumeError(std::move(Err));
      return;
    }
    while (End > Begin) {
      --End;
      const uint32_t Bucket =
          read32le(Part.data() + (End - Begin) * sizeof(uint32_t));
      if (Bucket >= Buckets)
        return;
      Links[End] =
          std::exchange(Starts[Bucket], First + static_cast<uint32_t>(End));
    }
  }
  Heads = std::move(Starts);
  Next = std::move(Links);
}

std::optional<TypeIndex> PDBTypeDefinitionIndex::find(TypeIndex Forward) const {
  if (Heads.empty() || Forward.isSimple())
    return std::nullopt;
  const auto Record = Types.tryGetType(Forward);
  if (!Record || !isUdtForwardRef(*Record))
    return std::nullopt;
  auto Query = llvm::pdb::hashTagRecord(*Record);
  if (!Query) {
    llvm::consumeError(Query.takeError());
    return std::nullopt;
  }

  // LLVM's tag hash selects candidates. A declaration with a unique name
  // requires that name even if the displayed names agree.
  const auto SameName = [](const auto &Declaration, const auto &Candidate) {
    if (!Declaration.hasUniqueName())
      return Declaration.getName() == Candidate.getName();
    return Candidate.hasUniqueName() &&
           Declaration.getUniqueName() == Candidate.getUniqueName();
  };
  for (uint32_t I = Heads[Query->FullRecordHash % Heads.size()]; I;
       I = Next[I - TypeIndex::FirstNonSimpleIndex]) {
    const auto Candidate = Types.tryGetType(TypeIndex(I));
    if (!Candidate)
      return std::nullopt;
    if (Candidate->kind() != Record->kind())
      continue;
    auto Match = llvm::pdb::hashTagRecord(*Candidate);
    if (!Match) {
      llvm::consumeError(Match.takeError());
      return std::nullopt;
    }
    if (Match->FullRecordHash != Query->FullRecordHash)
      continue;
    if (Query->isTag2Record()
            ? SameName(Query->getTag2Record(), Match->getTag2Record())
            : SameName(Query->getRecord(), Match->getRecord()))
      return TypeIndex(I);
  }
  return std::nullopt;
}

PDBTypeStream::PDBTypeStream(const llvm::pdb::PDBFile &File, uint32_t Index)
    : Stream(File, Index) {
  PDBStreamBytes::Room Copy;
  llvm::pdb::TpiStreamHeader Header;
  const auto Bytes = Stream.read(0, sizeof(Header), Copy);
  if (Bytes.empty())
    return;
  std::memcpy(&Header, Bytes.data(), sizeof(Header));
  if (Header.Version != llvm::pdb::PdbTpiV80 ||
      Header.HeaderSize != sizeof(Header) ||
      Header.TypeRecordBytes > Stream.size() - sizeof(Header) ||
      Header.TypeIndexBegin < TypeIndex::FirstNonSimpleIndex ||
      Header.TypeIndexBegin >= Header.TypeIndexEnd)
    return;
  RecordBytes = Header.TypeRecordBytes;
  First = Header.TypeIndexBegin;
  Past = Header.TypeIndexEnd;
  readRuns(File, Header);
}

void PDBTypeStream::forEachHashed(
    const llvm::BitVector &Wanted,
    llvm::function_ref<void(uint32_t Type, uint32_t Bucket)> Visit) const {
  constexpr size_t Run = limits::debug::kPDBSignatureRunRecords;
  const size_t Values = HashValues ? count() : 0;
  parallelForEach((Values + Run - 1) / Run, [&](auto Claim, size_t Total) {
    PDBStreamBytes::Room Copy;
    for (size_t Next = Claim(); Next < Total; Next = Claim()) {
      const size_t Begin = Next * Run;
      const size_t End = std::min(Values, Begin + Run);
      const auto Bytes = Hashes.read(
          static_cast<uint32_t>(HashOffset + Begin * sizeof(uint32_t)),
          static_cast<uint32_t>((End - Begin) * sizeof(uint32_t)), Copy);
      for (size_t I = 0; I < Bytes.size() / sizeof(uint32_t); ++I) {
        const uint32_t Bucket = read32le(Bytes.data() + I * sizeof(uint32_t));
        if (Bucket < Wanted.size() && Wanted[Bucket])
          Visit(First + static_cast<uint32_t>(Begin + I), Bucket);
      }
    }
  });
}

std::optional<CVType> PDBTypeStream::Reader::find(TypeIndex Type) {
  const uint32_t Index = Type.getIndex();
  if (Index < Types.First || Index >= Types.Past)
    return std::nullopt;
  const auto &Runs = Types.Runs;
  if (Index < At || (NextRun < Runs.size() && Index >= Runs[NextRun].Type)) {
    // Sorted signature requests usually cross a single run. Read its
    // recorded offset directly, even if the last record was in another block.
    if (Index >= At &&
        (NextRun + 1 == Runs.size() || Index < Runs[NextRun + 1].Type)) {
      ++NextRun;
    } else {
      const auto Next =
          llvm::upper_bound(Runs, Index, [](uint32_t I, const RunStart &R) {
            return I < R.Type;
          });
      NextRun = static_cast<uint32_t>(Next - Runs.begin());
    }
    // Signature lists walk many successive runs in type order. A run can
    // start in an unrelated file block. Only touch a valid mapped byte.
    if (NextRun < Runs.size() && Runs[NextRun].Offset < Types.RecordBytes) {
      const auto Next = Types.Stream.blockTail(
          Runs[NextRun].Offset + sizeof(llvm::pdb::TpiStreamHeader));
      if (!Next.empty())
        LLVM_PREFETCH(Next.data(), /*RW=*/0, /*Locality=*/2);
    }
    const RunStart &Run = Runs[NextRun - 1];
    At = Run.Type;
    Offset = Run.Offset;
    Length = 0;
    Tail = {};
  }
  if (Index == At && Length)
    return CVType(Types.read(Offset, Length, Copy));

  // An in-order query can start after the last record, in the same
  // mapped block. A seek starts at the run's first prefix.
  auto Block = Tail;
  uint32_t Pos = Offset + Length;
  const uint32_t Start = Length ? At + 1 : At;
  for (uint32_t Current = Start;; ++Current) {
    // Each length determines where to read the next prefix. While
    // skipping records, bring later bytes of this mapped block closer.
    // A split record still goes through recordBytes and the normal copy.
    constexpr size_t Ahead = limits::debug::kPDBTypeReadAheadBytes;
    if (Current != Index && Block.size() > Ahead) {
      LLVM_PREFETCH(Block.data() + Ahead, /*RW=*/0, /*Locality=*/2);
      LLVM_PREFETCH(Block.data() + Ahead / 2, /*RW=*/0, /*Locality=*/2);
    }
    const auto Before = Block;
    const uint32_t Bytes = Types.recordBytes(Pos, Copy, Block);
    if (Bytes == 0) {
      NextRun = 0;
      return std::nullopt;
    }
    if (Current == Index) {
      At = Index;
      Offset = Pos;
      Length = Bytes;
      Tail = Block;
      if (Bytes <= Before.size())
        return CVType(Before.take_front(Bytes));
      return CVType(Types.read(Pos, Bytes, Copy));
    }
    Pos += Bytes;
  }
}

llvm::ArrayRef<uint8_t> PDBTypeStream::read(uint32_t Offset, uint32_t Size,
                                            PDBStreamBytes::Room &Copy) const {
  if (Offset > RecordBytes || Size > RecordBytes - Offset)
    return {};
  return Stream.read(Offset + sizeof(llvm::pdb::TpiStreamHeader), Size, Copy);
}

uint32_t PDBTypeStream::recordBytes(uint32_t Offset, PDBStreamBytes::Room &Copy,
                                    llvm::ArrayRef<uint8_t> &Block) const {
  // Most lookups walk several adjacent length prefixes. Map their file
  // block once. The last prefix can itself straddle discontiguous blocks.
  if (Block.empty()) {
    if (Offset >= RecordBytes)
      return 0;
    Block = Stream.blockTail(Offset + sizeof(llvm::pdb::TpiStreamHeader))
                .take_front(RecordBytes - Offset);
  }
  const auto Prefix = Block.size() >= sizeof(RecordPrefix)
                          ? Block
                          : read(Offset, sizeof(RecordPrefix), Copy);
  if (Prefix.empty())
    return 0;
  const uint32_t Bytes = read16le(Prefix.data()) + sizeof(uint16_t);
  if (Bytes < sizeof(RecordPrefix))
    return 0;
  if (Bytes <= Block.size()) {
    Block = Block.drop_front(Bytes);
    return Bytes;
  }
  Block = {};
  return Bytes <= RecordBytes - Offset ? Bytes : 0;
}

void PDBTypeStream::readRuns(const llvm::pdb::PDBFile &File,
                             const llvm::pdb::TpiStreamHeader &Header) {
  PDBStreamBytes::Room Copy;
  if (Header.HashStreamIndex != llvm::pdb::kInvalidStreamIndex)
    Hashes = PDBStreamBytes(File, Header.HashStreamIndex);
  if (Header.HashKeySize == sizeof(uint32_t) &&
      Header.HashValueBuffer.Off >= 0 &&
      Header.HashValueBuffer.Length == uint64_t(count()) * sizeof(uint32_t) &&
      Header.NumHashBuckets >= llvm::pdb::MinTpiHashBuckets &&
      Header.NumHashBuckets <= llvm::pdb::MaxTpiHashBuckets) {
    HashOffset = static_cast<uint32_t>(Header.HashValueBuffer.Off);
    HashValues =
        uint64_t(HashOffset) + Header.HashValueBuffer.Length <= Hashes.size();
    Buckets = Header.NumHashBuckets;
  }
  llvm::ArrayRef<uint8_t> Listed;
  if (Header.IndexOffsetBuffer.Off >= 0)
    Listed = Hashes.read(static_cast<uint32_t>(Header.IndexOffsetBuffer.Off),
                         Header.IndexOffsetBuffer.Length, Copy);
  Runs.reserve(Listed.size() / sizeof(RunStart) + 1);
  for (; Listed.size() >= sizeof(RunStart);
       Listed = Listed.drop_front(sizeof(RunStart)))
    Runs.push_back(
        {read32le(Listed.data()), read32le(Listed.data() + sizeof(uint32_t))});
  const auto InOrder = [&] {
    if (Runs.empty() || Runs.front().Type != First ||
        Runs.front().Offset != 0 || Runs.back().Type >= Past)
      return false;
    for (size_t I = 1; I < Runs.size(); ++I)
      if (Runs[I].Type <= Runs[I - 1].Type ||
          Runs[I].Offset <= Runs[I - 1].Offset)
        return false;
    return true;
  };
  if (InOrder())
    return;
  Runs.assign(1, {First, 0});
  uint32_t Offset = 0;
  llvm::ArrayRef<uint8_t> Block;
  for (uint32_t Type = First; Type < Past; ++Type) {
    if (Offset - Runs.back().Offset >= limits::debug::kPDBTypeRunBytes)
      Runs.push_back({Type, Offset});
    const uint32_t Bytes = recordBytes(Offset, Copy, Block);
    if (Bytes == 0)
      break;
    Offset += Bytes;
  }
}

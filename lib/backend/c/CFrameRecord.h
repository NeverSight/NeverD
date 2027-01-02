//===- CFrameRecord.h - Layout of a frame's C record -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A frame that stays one object prints as a record whose members keep the
/// original's distances. A gap member holds the bytes nothing uses, except
/// where the C compiler leaves the same bytes out by itself.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CFRAMERECORD_H
#define NEVERD_LIB_BACKEND_C_CFRAMERECORD_H

#include "CDisplayFrameRecord.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

/// The largest alignment every C compiler of the target gives a scalar member
/// of its own size.
constexpr uint64_t scalarMemberAlignLimit(Arch A, BinaryFormat Format) {
  if (A == Arch::X64 || A == Arch::AArch64)
    return 16;
  // i386's System V ABI aligns eight bytes to four.
  if (A == Arch::X86 && Format == BinaryFormat::COFF)
    return 8;
  if (A == Arch::M68K)
    return kM68KABIAlignment;
  return isAVR(A) ? 1 : 4;
}

/// Disjoint runs of a frame's bytes, by where each begins.
class FrameByteSet {
public:
  /// Adds what no earlier run holds of [\p Begin, \p End).
  void add(int64_t Begin, int64_t End) {
    while (Begin < End) {
      if (const auto Held = holding(Begin); Held != Runs.end()) {
        Begin = Held->second;
        continue;
      }
      const auto Next = Runs.lower_bound(Begin);
      const int64_t Rest =
          Next == Runs.end() ? End : std::min(End, Next->first);
      Runs.emplace(Begin, Rest);
      Begin = Rest;
    }
  }
  void clear() { Runs.clear(); }

  /// The run that holds \p At, or else the bytes up to the next one, which
  /// begins no later than \p End.
  std::pair<bool, int64_t> from(int64_t At, int64_t End) const {
    if (const auto Held = holding(At); Held != Runs.end())
      return {true, std::min(End, Held->second)};
    const auto Next = Runs.lower_bound(At);
    return {false, Next == Runs.end() ? End : std::min(End, Next->first)};
  }

private:
  std::map<int64_t, int64_t>::const_iterator holding(int64_t At) const {
    const auto Next = Runs.upper_bound(At);
    if (Next == Runs.begin() || std::prev(Next)->second <= At)
      return Runs.end();
    return std::prev(Next);
  }

  std::map<int64_t, int64_t> Runs;
};

/// Places the members of a record as a C compiler of the target does.
class CFrameRecordLayout {
public:
  CFrameRecordLayout(Arch A, BinaryFormat Format)
      : TheArch(A), Limit(scalarMemberAlignLimit(A, Format)) {}

  /// Whether the compiler leaves out the bytes up to \p Offset where a member
  /// of type \p Type, or a byte when null, comes next.
  bool pads(uint64_t Offset, const TypeRef &Type) const {
    return roundsTo(Offset, leastAlignmentOf(Type), largestAlignmentOf(Type));
  }
  /// Whether it rounds the record's size up to \p Size.
  bool rounds(uint64_t Size) const { return roundsTo(Size, Least, Largest); }
  /// Notes a member of type \p Type that fills the bytes up to \p Next.
  void add(const TypeRef &Type, uint64_t Next) {
    Least = std::max(Least, leastAlignmentOf(Type));
    Largest = std::max(Largest, largestAlignmentOf(Type));
    End = Next;
  }
  /// Where the members noted so far end.
  uint64_t end() const { return End; }
  /// Asks the compiler to align an object of the record to \p Wanted bytes. It
  /// refuses to be asked for less than the record has by itself.
  std::string alignedTo(uint64_t Wanted) const {
    if (Wanted <= Least)
      return {};
    return "_Alignas(" + std::to_string(std::max(Wanted, Largest)) + ") ";
  }

private:
  // C alignments are powers of two. If both bounds round to the same
  // position, so does every alignment between them.
  bool roundsTo(uint64_t Next, uint64_t Min, uint64_t Max) const {
    return llvm::alignTo(End, Min) == Next && llvm::alignTo(End, Max) == Next;
  }

  /// The alignment every compiler guarantees, or 1 where none is known.
  uint64_t leastAlignmentOf(const TypeRef &Type) const {
    if (Type && Type->Kind == NdTypeKind::Array)
      return leastAlignmentOf(Type->ElemType);
    if (!Type || !llvm::isPowerOf2_64(Type->Size) ||
        (Type->Kind != NdTypeKind::Int && Type->Kind != NdTypeKind::Float &&
         Type->Kind != NdTypeKind::Ptr))
      return 1;
    // The 68000 ABI guarantees two bytes for 32-bit integers and pointers.
    // Some C compilers align those members to four.
    if (TheArch == Arch::M68K && Type->Size == sizeof(uint32_t) &&
        Type->Kind != NdTypeKind::Float)
      return kM68KABIAlignment;
    return Type->Size <= Limit ? Type->Size : 1;
  }
  /// No compiler aligns a member of type \p Type to more.
  static uint64_t largestAlignmentOf(const TypeRef &Type) {
    if (!Type || !Type->Size)
      return 1;
    if (Type->Kind == NdTypeKind::Array)
      return largestAlignmentOf(Type->ElemType);
    if (const uint64_t Stated = cDisplayFrameRecordAlignment(Type))
      return Stated;
    // An x87 number takes as many bytes as it is aligned to. The size of any
    // other object is a multiple of its alignment.
    if (Type->Kind == NdTypeKind::Float && Type->Size > sizeof(double))
      return kSyntheticStackAlignment;
    return std::min(uint64_t{1} << llvm::countr_zero(Type->Size),
                    kSyntheticStackAlignment);
  }

  Arch TheArch;
  uint32_t Limit;
  uint64_t End = 0;
  uint64_t Least = 1;
  uint64_t Largest = 1;
};

/// What the program does with a run of a frame's bytes that no member names.
struct CFrameBytes {
  /// Something of the function's own names them: an access, or the address of
  /// the first.
  bool Used = false;
  /// An address the function hands on leads there.
  bool Reached = false;
  /// Where the run ends.
  uint64_t End = 0;
};

/// The members of a frame's record, with an array for each run of bytes
/// between them. Such an array is named by its place where the program may use
/// it. What nothing uses is a gap, named by its offset as IDA names a
/// structure's gaps, but for the bytes the compiler leaves out by itself.
class CFrameRecordMembers {
public:
  /// Tells of the byte at an offset, and how far that goes, up to an end.
  using BytesAt = std::function<CFrameBytes(uint64_t At, uint64_t End)>;
  /// The name an array that begins at an offset has by its place.
  using PlaceAt = std::function<std::string(uint64_t At)>;

  /// \p Names are the names the members have.
  CFrameRecordMembers(Arch A, BinaryFormat Format, std::set<std::string> Names,
                      BytesAt Bytes, PlaceAt Place)
      : Layout(A, Format), Names(std::move(Names)), Bytes(std::move(Bytes)),
        Place(std::move(Place)) {}

  /// Adds the member that \p Declaration declares, \p Size bytes of type
  /// \p Type at \p Offset.
  void add(uint64_t Offset, const TypeRef &Type, uint64_t Size,
           std::string Declaration) {
    fill(Offset, [&] { return Layout.pads(Offset, Type); });
    Members.push_back(std::move(Declaration));
    Layout.add(Type, Offset + Size);
  }
  /// Ends the record at \p Size bytes.
  void finish(uint64_t Size) {
    fill(Size, [&] { return Layout.rounds(Size); });
  }

  bool empty() const { return Members.empty(); }
  /// The members' declarations, each on a line of its own.
  std::string text(llvm::StringRef Indent) const {
    std::string Text;
    for (const std::string &Member : Members)
      Text += Indent.str() + Member + ";\n";
    return Text;
  }
  /// See CFrameRecordLayout::alignedTo.
  std::string alignedTo(uint64_t Wanted) const {
    return Layout.alignedTo(Wanted);
  }

private:
  /// Names the bytes up to \p End. \p Padded says whether the compiler leaves
  /// out those that are left.
  void fill(uint64_t End, llvm::function_ref<bool()> Padded) {
    for (uint64_t At; (At = Layout.end()) < End;) {
      if (!uses(At, End) && Padded())
        return;
      CFrameBytes Run = Bytes(At, End);
      const bool Named = Run.Used || Run.Reached;
      while (!Named && Run.End < End) {
        const CFrameBytes Next = Bytes(Run.End, End);
        if (Next.Used || Next.Reached)
          break;
        Run.End = Next.End;
      }
      std::string Name = Named ? Place(At) : "gap" + llvm::utohexstr(At);
      while (!Names.insert(Name).second)
        Name += '_';
      Members.push_back("uint8_t " + Name + "[" + std::to_string(Run.End - At) +
                        "]");
      Layout.add(nullptr, Run.End);
    }
  }
  /// Whether something of the function's own names a byte of [\p At, \p End).
  bool uses(uint64_t At, uint64_t End) const {
    while (At < End) {
      const CFrameBytes Run = Bytes(At, End);
      if (Run.Used)
        return true;
      At = Run.End;
    }
    return false;
  }

  CFrameRecordLayout Layout;
  std::vector<std::string> Members;
  std::set<std::string> Names;
  BytesAt Bytes;
  PlaceAt Place;
};

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_CFRAMERECORD_H

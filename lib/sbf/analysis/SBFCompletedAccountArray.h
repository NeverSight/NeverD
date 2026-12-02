//===- SBFCompletedAccountArray.h - Checked account iterator --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Relational facts for the completed ABIv1 parser array and its iterator.
/// Each descriptor denotes cursor=A+48*i and remaining=n-i for one i<=n.
/// A partially advanced descriptor retains its old index until both writes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SBF_ANALYSIS_SBFCOMPLETEDACCOUNTARRAY_H
#define NEVERD_LIB_SBF_ANALYSIS_SBFCOMPLETEDACCOUNTARRAY_H

#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/runtime/SBFSemantics.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::sbf::callx_detail {

// A marked pointer must cover the eight words written by the bounded
// formatter at offsets 0 through 56.
constexpr uint64_t kBoundedAllocationBytes = 64;
constexpr int64_t kRecordPointerFieldOffset = 176;

// An initialized-record pointer stored in a checked allocation made after
// parsing has offset one. Its cell cannot alias a checked parser box, even if
// a later path join forgets the allocation's size and order witnesses.
inline bool isInitializedRecordMarker(RegisterValue Marker) {
  return Marker.ValueKind == RegisterValue::Kind::Constant &&
         Marker.Value == 11 && (Marker.Offset == 0 || Marker.Offset == 1);
}

inline bool isLaterRecordMarker(RegisterValue Marker) {
  return isInitializedRecordMarker(Marker) && Marker.Offset == 1;
}

// In Cells, a symbolic value on a pointer word certifies that the word still
// equals this checked later allocation. Its head must be rechecked before a
// load can use the initialized-record fact; the witness alone says nothing
// about writes to the allocation after it was stored.
inline bool isRecordHeadPointerWitness(RegisterValue Marker) {
  return Marker.ValueKind == RegisterValue::Kind::SymbolicAddress &&
         Marker.Offset == 0;
}

// A pointer cell can retain the complete set of captured object fields at
// +176 after the scalar table widens their pointer values. Each field must
// still carry an initialized-record marker when the pointer is loaded.
inline bool isRecordFieldPointerWitnessSet(const ProvenValueSet &Values) {
  return !Values.unknown() && !Values.values().empty() &&
         llvm::all_of(Values.values(), [](RegisterValue Value) {
           return Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
                  Value.Offset == kRecordPointerFieldOffset;
         });
}

// A merged source may name several cells. A marker proves the loaded value
// only when every complete address alternative still carries that same fact.
inline RegisterValue
commonCompletedCellMarker(const ProvenValueSet &Bases, int64_t Offset,
                          const StoredRegisterMemory &Cells) {
  if (Bases.unknown())
    return {};
  std::optional<RegisterValue> Common;
  for (const auto &Base : Bases.values()) {
    const auto Address = memoryAddress(Base, Offset);
    if (!Address)
      return {};
    const auto Marker = Cells.readValues(*Address).singleton();
    if (Marker.ValueKind == RegisterValue::Kind::Unknown ||
        (Common && *Common != Marker))
      return {};
    Common = Marker;
  }
  return Common.value_or(RegisterValue{});
}

// Marker 8's offset names an optional older heap allocation. Different
// names still agree that the stored pointer covers 64 bytes below the array.
// A path with no marker supplies no such fact.
template <typename CommonBound>
inline void meetBoundedAllocationMarkers(StoredRegisterMemory &Left,
                                         const StoredRegisterMemory &Right,
                                         CommonBound Resolve) {
  llvm::SmallVector<std::pair<RegisterValue, uint64_t>, 4> SharedBounds;
  llvm::SmallVector<std::pair<RegisterValue, ProvenValueSet>, 4>
      SharedWitnesses;
  Left.visitCells(
      [&](const RegisterValue &Address, const ProvenValueSet &Value) {
        const auto First = Value.singleton();
        const auto &RightValues = Right.readValues(Address);
        const auto Second = RightValues.singleton();
        const auto BoundedMarker = [](RegisterValue Marker) {
          return Marker.ValueKind == RegisterValue::Kind::Constant &&
                 Marker.Value == 8 && Marker.Offset >= 0;
        };
        const bool LeftWitness = isRecordHeadPointerWitness(First) ||
                                 isRecordFieldPointerWitnessSet(Value);
        const bool RightWitness = isRecordHeadPointerWitness(Second) ||
                                  isRecordFieldPointerWitnessSet(RightValues);
        if (isRecordFieldPointerWitnessSet(Value) &&
            isRecordFieldPointerWitnessSet(RightValues)) {
          auto Joined = Value;
          Joined.join(RightValues);
          if (isRecordFieldPointerWitnessSet(Joined))
            SharedWitnesses.emplace_back(Address, std::move(Joined));
          else
            SharedBounds.emplace_back(Address, 0);
          return;
        }
        if (BoundedMarker(First) && BoundedMarker(Second) &&
            First.Offset != Second.Offset) {
          const uint64_t Bound =
              Resolve(Address, static_cast<uint64_t>(First.Offset),
                      static_cast<uint64_t>(Second.Offset));
          SharedBounds.emplace_back(Address, Bound);
        } else if ((LeftWitness && (RightWitness || BoundedMarker(Second))) ||
                   (RightWitness && BoundedMarker(First))) {
          // Distinct head and field witnesses cannot share a pointer identity;
          // their common fact is only the checked 64-byte allocation.
          if (First != Second)
            SharedBounds.emplace_back(Address, 0);
        }
      });
  Left.meet(Right);
  for (const auto &[Address, Bound] : SharedBounds)
    Left.writeValues(Address, RegisterValue{RegisterValue::Kind::Constant, 8,
                                            static_cast<int64_t>(Bound)});
  for (const auto &[Address, Witnesses] : SharedWitnesses)
    Left.writeValues(Address, Witnesses);
}

inline void meetBoundedAllocationMarkers(StoredRegisterMemory &Left,
                                         const StoredRegisterMemory &Right) {
  meetBoundedAllocationMarkers(
      Left, Right,
      [](const RegisterValue &, uint64_t, uint64_t) { return uint64_t{0}; });
}

constexpr uint16_t registerBit(unsigned Register) {
  return uint16_t{1} << Register;
}

// Independent contents of the 40-byte second box. A duplicate record shares
// the same box. Clearing one flag removes that guarantee for every record.
enum CheckedBoxField : uint8_t {
  BorrowZero = 1,
  DataInInput = 2,
  LengthBounded = 4,
  AllBoxFields = BorrowZero | DataInInput | LengthBounded
};

inline uint8_t touchedBoxFields(uint64_t Offset, uint64_t Width) {
  uint8_t Touched = 0;
  for (unsigned Field = 0; Field < 3; ++Field) {
    const unsigned Start = 16 + Field * sizeof(uint64_t);
    if (Offset < Start + sizeof(uint64_t) && Start < Offset + Width)
      Touched |= 1u << Field;
  }
  return Touched;
}

inline uint16_t updatedArraySizeCarriers(uint16_t Sizes, uint16_t Counts,
                                         const MedInstruction &I) {
  if (I.Call != CallKind::None)
    return 0;
  if (!I.Semantics.WritesDestination)
    return Sizes;
  const auto Dst = registerBit(I.Dst);
  const bool Copy = I.Op == Operation::Mov && I.Form == OperandForm::DstSrc &&
                    (Sizes & registerBit(I.Src));
  const bool Scale =
      I.Op == Operation::Mul && I.Form == OperandForm::DstImm &&
      normalizeImmediate(I.Immediate, I.Semantics.Immediate) == 48 &&
      (Counts & Dst);
  Sizes &= ~Dst;
  if (I.Width == kDoubleWordBitWidth && (Copy || Scale))
    Sizes |= Dst;
  return Sizes;
}

struct CompletedArrayIterator {
  // Stack displacement from the original descriptor. Frame rebasing moves
  // both cells by the same delta.
  int32_t CursorOffset = 0;
  uint16_t CursorRegisters = 0;
  uint16_t RemainingRegisters = 0;
  uint16_t AdvancedCursorRegisters = 0;
  uint16_t DecrementedRemainingRegisters = 0;
  uint16_t CurrentRecordRegisters = 0;
  // A completed cursor advance leaves these registers naming earlier
  // initialized records. A later nonzero remaining guard proves their next
  // records exist, without conflating them with the advanced cursor.
  uint16_t PreviousRecordRegisters = 0;
  uint16_t PreviousRemainingRegisters = 0;
  bool Nonempty : 1 = false;
  bool CursorStored : 1 = false;
  bool RemainingStored : 1 = false;
  bool AtStart : 1 = true;
  // A nonzero guard on the current remaining count certifies that advancing
  // once more from the previous cursor and count is exact.
  bool CanSkipNext : 1 = false;

  void meet(const CompletedArrayIterator &Other) {
    CursorRegisters &= Other.CursorRegisters;
    RemainingRegisters &= Other.RemainingRegisters;
    AdvancedCursorRegisters &= Other.AdvancedCursorRegisters;
    DecrementedRemainingRegisters &= Other.DecrementedRemainingRegisters;
    CurrentRecordRegisters &= Other.CurrentRecordRegisters;
    PreviousRecordRegisters &= Other.PreviousRecordRegisters;
    PreviousRemainingRegisters &= Other.PreviousRemainingRegisters;
    Nonempty &= Other.Nonempty;
    AtStart &= Other.AtStart;
    CanSkipNext &= Other.CanSkipNext;
  }

  void forgetRegisters(uint16_t Written) {
    CursorRegisters &= ~Written;
    RemainingRegisters &= ~Written;
    AdvancedCursorRegisters &= ~Written;
    DecrementedRemainingRegisters &= ~Written;
    CurrentRecordRegisters &= ~Written;
    PreviousRecordRegisters &= ~Written;
    PreviousRemainingRegisters &= ~Written;
  }

  void selectNonempty() {
    if (CursorStored || RemainingStored)
      return;
    Nonempty = true;
    CurrentRecordRegisters |= CursorRegisters;
  }

  void transferRegister(const MedInstruction &I, bool LoadsCursor,
                        bool LoadsRemaining) {
    const uint16_t Dst = registerBit(I.Dst);
    const uint16_t Src = registerBit(I.Src);
    const bool Copy = I.Op == Operation::Mov && I.Form == OperandForm::DstSrc &&
                      I.Width == kDoubleWordBitWidth;
    const bool Add = I.Op == Operation::Add && I.Form == OperandForm::DstImm &&
                     I.Width == kDoubleWordBitWidth;
    const uint64_t Amount =
        Add ? normalizeImmediate(I.Immediate, I.Semantics.Immediate) : 0;
    const bool Cursor =
        (Copy && (CursorRegisters & Src)) || (LoadsCursor && !CursorStored);
    const bool Remaining = (Copy && (RemainingRegisters & Src)) ||
                           (LoadsRemaining && !RemainingStored);
    // i<n<=255 and A is a checked heap base, so both operations are exact
    // in unsigned 64-bit arithmetic on the selected nonempty edge.
    const bool Advanced =
        (Copy && (AdvancedCursorRegisters & Src)) ||
        (LoadsCursor && CursorStored) ||
        (Amount == 48 && Nonempty && (CursorRegisters & Dst)) ||
        (Amount == 96 && CanSkipNext && (PreviousRecordRegisters & Dst));
    const bool Decremented =
        (Copy && (DecrementedRemainingRegisters & Src)) ||
        (LoadsRemaining && RemainingStored) ||
        (Amount == UINT64_MAX && Nonempty && (RemainingRegisters & Dst)) ||
        (Amount == UINT64_MAX - 1 && CanSkipNext &&
         (PreviousRemainingRegisters & Dst));
    const bool Record =
        (Copy && (CurrentRecordRegisters & Src)) || (Cursor && Nonempty);
    const bool Previous = Copy && (PreviousRecordRegisters & Src);
    const bool PreviousRemaining = Copy && (PreviousRemainingRegisters & Src);
    forgetRegisters(Dst);
    if (Cursor)
      CursorRegisters |= Dst;
    if (Remaining)
      RemainingRegisters |= Dst;
    if (Advanced)
      AdvancedCursorRegisters |= Dst;
    if (Decremented)
      DecrementedRemainingRegisters |= Dst;
    if (Record)
      CurrentRecordRegisters |= Dst;
    if (Previous)
      PreviousRecordRegisters |= Dst;
    if (PreviousRemaining)
      PreviousRemainingRegisters |= Dst;
  }

  void finishStores(bool AdvancedCursor, bool DecrementedRemaining) {
    CursorStored |= AdvancedCursor;
    RemainingStored |= DecrementedRemaining;
    if (!CursorStored || !RemainingStored)
      return;
    PreviousRecordRegisters = CurrentRecordRegisters;
    PreviousRemainingRegisters = RemainingRegisters;
    CursorRegisters = std::exchange(AdvancedCursorRegisters, 0);
    RemainingRegisters = std::exchange(DecrementedRemainingRegisters, 0);
    Nonempty = CursorStored = RemainingStored = AtStart = false;
    CanSkipNext = false;
  }

  bool operator==(const CompletedArrayIterator &) const = default;
};

// The pair of source cells denotes an array whose records [0,count) have
// both box pointers and the input pointer initialized. A nonempty checked
// array is in the heap; the empty array has no protected record bytes.
// Marker 1 denotes the array pointer and 2 the matching count. Markers 3 and
// 4 denote copies in an output pair. Markers 5/6 identify the two cells of
// the tracked iterator. Its store phase describes their contents. Ordinary
// typed-memory invalidation protects every marker. Marker 7 carries a pointer
// to the borrow word at offset 16 of a checked second box. Marker 8 denotes
// a pointer to at least 64 bytes of a checked allocation below the array.
// Markers 9/10 are saved pointers to checked 32-byte first and 40-byte
// second boxes, respectively. Marker 11 is a pointer to one initialized
// record in the completed array; its index need not be known.
struct CompletedArrayPrefix {
  struct AllocationBelowArray {
    // Every name in this bounded return disjunction denotes the successful
    // result of the same checked bump call. A later branch may select one.
    std::vector<uint64_t> Captures;
    // The allocator result may be an exact affine value of an older capture
    // rather than a newly named one. All alternatives share this offset.
    int64_t BaseOffset = 0;
    uint64_t MinimumBytes = 0;
    // A checked request may be a bounded multiple of one retained scalar.
    // Only exact register copies carry that same request through the caller.
    uint64_t RequestStride = 0;
    uint16_t RequestCarriers = 0;

    bool operator==(const AllocationBelowArray &) const = default;
  };

  struct SavedAllocation {
    // A checked allocation's proved extent, or one marked pointer word
    // inside an older checked allocation when its full extent was forgotten.
    uint64_t Capture = 0;
    int64_t BaseOffset = 0;
    uint64_t MinimumBytes = 0;

    bool operator==(const SavedAllocation &) const = default;
  };

  struct AllocationOrder {
    uint64_t NewCapture = 0;
    int64_t NewBaseOffset = 0;
    uint64_t EarlierCapture = 0;
    int64_t EarlierBaseOffset = 0;

    bool operator==(const AllocationOrder &) const = default;
    bool operator<(const AllocationOrder &Other) const {
      return std::tie(NewCapture, NewBaseOffset, EarlierCapture,
                      EarlierBaseOffset) <
             std::tie(Other.NewCapture, Other.NewBaseOffset,
                      Other.EarlierCapture, Other.EarlierBaseOffset);
    }
  };

  StoredRegisterMemory Cells;
  RegisterValue ArraySource;
  // A capture created by the checked nonempty array allocation denotes A
  // even after joins with the empty path forget the scalar source cell. A
  // capture absent from another path keeps this implication; one defined on
  // that path without the proof does not.
  std::vector<uint64_t> NonemptyArrayBases;
  uint16_t ArrayRegisters = 0;
  // Only r0..r10 can carry the original count. Share the remaining bits of
  // this word with the nonempty certificate instead of widening every solver
  // state and summary, including images that never use the checked ABI.
  uint16_t CountRegisters : kRegisterCount = 0;
  // Every marked register names an initialized record whose next record is
  // also initialized. This survives destruction of the iterator descriptor.
  uint16_t NextRecordRegisters = 0;
  // A guarded iterator selection can name a complete record even after its
  // scalar address and iterator descriptor have been forgotten.
  uint16_t InitializedRecordRegisters = 0;
  uint16_t NonemptyOriginalCount : 1 = 0;
  uint16_t BoxFields : 3 = 0;
  // The +0 word of every committed record points to its 32-byte key in the
  // validated input. This is certified separately from the three core fields.
  uint16_t KeyPointerFields : 1 = 0;
  // Each bit certifies that the corresponding byte at +40..+42 of every
  // committed record is Boolean. The parser must prove each store, including
  // copies from an earlier record; validation of the input alone is not enough.
  uint16_t BooleanFields : 3 = 0;
  // When n is positive the live heap word lies in [heap_start+8, A].
  uint16_t HeapBelowArray : 1 = 0;
  // A path-joined older allocation B can additionally bound the live heap
  // cursor H<=B. Only matched downward bumps preserve this fence.
  std::optional<RegisterValue> HeapFence;
  // On the selected nonzero edge, every surviving array carrier names record
  // zero; an advanced iterator is a different value and loses that role.
  uint16_t FirstBoxRegisters = 0;
  // A first-box base advanced by 16 still has 16 checked bytes remaining.
  uint16_t FirstBoxTailRegisters = 0;
  uint16_t SecondBoxRegisters = 0;
  uint16_t SecondBoxBorrowRegisters = 0;
  uint16_t BoundedAllocationRegisters = 0;
  // A bounded pointer can carry the stronger fact that its whole 64-byte
  // extent is below one earlier checked allocation. The capture is the base
  // of that earlier allocation; only carriers of this same relation share it.
  uint16_t BoundedBelowSavedRegisters = 0;
  uint64_t BoundedBelowSavedCapture = 0;
  std::optional<CompletedArrayIterator> Iterator;
  // For a matched bump result B, a successful allocation of at least R
  // bytes from an old cursor H<=A has B+[0,R) strictly below A.
  std::optional<AllocationBelowArray> Allocation;
  // An earlier successful bump remains below A after a later bump replaces
  // Allocation. Keep only capture identities and guaranteed byte counts.
  std::vector<SavedAllocation> SavedAllocations;
  // While the checked heap cursor remains below the array, each matched
  // downward bump is below every earlier checked allocation on that path.
  // Retain older allocations with a known pointer field or a certified
  // initialized record cell: those are the alias facts later writes use.
  std::vector<AllocationOrder> AllocationOrders;

  bool writeInsideCheckedFirstBox(unsigned Base, int64_t Offset,
                                  uint64_t Width) const {
    if (Offset < 0)
      return false;
    const uint64_t Start = static_cast<uint64_t>(Offset);
    return ((FirstBoxRegisters & registerBit(Base)) && Start <= 32 &&
            Width <= 32 - Start) ||
           ((FirstBoxTailRegisters & registerBit(Base)) && Start <= 16 &&
            Width <= 16 - Start);
  }

  bool isNonemptyArrayBase(RegisterValue Value) const {
    return Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
           Value.Offset == 0 &&
           std::binary_search(NonemptyArrayBases.begin(),
                              NonemptyArrayBases.end(), Value.Value);
  }

  void rememberMarkedRecordCells() {
    if (!HeapBelowArray)
      return;
    // Marker 11/1 was written inside a checked allocation after parsing.
    // The live cursor has only moved down through matched bumps while this
    // heap relation held. Before another bump, even a forgotten allocation
    // extent therefore leaves this marked word above the new result.
    Cells.visitScalarCells([&](const RegisterValue &Cell, unsigned Width,
                               const ProvenValueSet &Value) {
      if (Width == sizeof(uint64_t) &&
          Cell.ValueKind == RegisterValue::Kind::SymbolicAddress &&
          isLaterRecordMarker(Value.singleton()) &&
          !writeInsideAllocation(ProvenValueSet(Cell), 0, Width))
        rememberAllocation({Cell.Value, Cell.Offset, Width});
    });
  }

  std::vector<std::pair<uint64_t, int64_t>>
  pointerBearingAllocations(const StoredRegisterMemory &Facts) const {
    std::vector<std::pair<uint64_t, int64_t>> Result;
    const auto Include = [&](const RegisterValue &Cell, unsigned Width) {
      if (Width != sizeof(uint64_t) ||
          Cell.ValueKind != RegisterValue::Kind::SymbolicAddress)
        return;
      const auto Fits = [&](int64_t BaseOffset, uint64_t MinimumBytes) {
        const __int128 Position =
            static_cast<__int128>(Cell.Offset) - BaseOffset;
        return Position >= 0 && MinimumBytes >= Width &&
               static_cast<unsigned __int128>(Position) <= MinimumBytes - Width;
      };
      if (Allocation &&
          std::binary_search(Allocation->Captures.begin(),
                             Allocation->Captures.end(), Cell.Value) &&
          Fits(Allocation->BaseOffset, Allocation->MinimumBytes))
        Result.emplace_back(Cell.Value, Allocation->BaseOffset);
      auto Saved = std::lower_bound(
          SavedAllocations.begin(), SavedAllocations.end(), Cell.Value,
          [](const SavedAllocation &Part, uint64_t Capture) {
            return Part.Capture < Capture;
          });
      for (; Saved != SavedAllocations.end() && Saved->Capture == Cell.Value;
           ++Saved)
        if (Fits(Saved->BaseOffset, Saved->MinimumBytes))
          Result.emplace_back(Saved->Capture, Saved->BaseOffset);
    };
    Facts.visitScalarCells([&](const RegisterValue &Cell, unsigned Width,
                               const ProvenValueSet &Value) {
      if (!Value.unknown() &&
          std::any_of(Value.values().begin(), Value.values().end(),
                      [](const RegisterValue &Part) {
                        return Part.ValueKind ==
                               RegisterValue::Kind::SymbolicAddress;
                      }))
        Include(Cell, Width);
    });
    Cells.visitScalarCells([&](const RegisterValue &Cell, unsigned Width,
                               const ProvenValueSet &Value) {
      if (isInitializedRecordMarker(Value.singleton()))
        Include(Cell, Width);
    });
    std::sort(Result.begin(), Result.end());
    Result.erase(std::unique(Result.begin(), Result.end()), Result.end());
    return Result;
  }

  void rememberAllocationOrder(
      uint64_t NewCapture, int64_t NewBaseOffset,
      llvm::ArrayRef<std::pair<uint64_t, int64_t>> Earlier) {
    for (const auto &[Capture, BaseOffset] : Earlier) {
      if (Capture == NewCapture)
        continue;
      const AllocationOrder Fact{NewCapture, NewBaseOffset, Capture,
                                 BaseOffset};
      const auto It = std::lower_bound(AllocationOrders.begin(),
                                       AllocationOrders.end(), Fact);
      if (It == AllocationOrders.end() || *It != Fact)
        AllocationOrders.insert(It, Fact);
    }
  }

  const SavedAllocation *findSavedAllocation(uint64_t Capture,
                                             int64_t BaseOffset) const {
    const auto Key = std::pair{Capture, BaseOffset};
    const auto It = std::lower_bound(
        SavedAllocations.begin(), SavedAllocations.end(), Key,
        [](const SavedAllocation &Saved, const auto &Needle) {
          return std::pair{Saved.Capture, Saved.BaseOffset} < Needle;
        });
    return It != SavedAllocations.end() && It->Capture == Capture &&
                   It->BaseOffset == BaseOffset
               ? &*It
               : nullptr;
  }

  void pruneAllocationOrders() {
    const auto Present = [&](uint64_t Capture, int64_t BaseOffset) {
      if (Allocation && Allocation->BaseOffset == BaseOffset &&
          std::binary_search(Allocation->Captures.begin(),
                             Allocation->Captures.end(), Capture))
        return true;
      return findSavedAllocation(Capture, BaseOffset) != nullptr;
    };
    std::erase_if(AllocationOrders, [&](const AllocationOrder &Fact) {
      return !Present(Fact.NewCapture, Fact.NewBaseOffset) ||
             !Present(Fact.EarlierCapture, Fact.EarlierBaseOffset);
    });
  }

  bool writeInLaterAllocation(const ProvenValueSet &Bases, int64_t Offset,
                              uint64_t Width, const RegisterValue &Cell,
                              unsigned CellWidth) const {
    if (!HeapBelowArray || Bases.unknown() || Bases.values().empty() ||
        Width == 0 || CellWidth == 0 ||
        Cell.ValueKind != RegisterValue::Kind::SymbolicAddress)
      return false;
    const auto Fits = [](int64_t Position, int64_t BaseOffset,
                         uint64_t MinimumBytes, uint64_t Bytes) {
      const __int128 Relative = static_cast<__int128>(Position) - BaseOffset;
      return Relative >= 0 && MinimumBytes >= Bytes &&
             static_cast<unsigned __int128>(Relative) <= MinimumBytes - Bytes;
    };
    for (const auto &Base : Bases.values()) {
      if (Base.ValueKind != RegisterValue::Kind::SymbolicAddress)
        return false;
      const __int128 Position = static_cast<__int128>(Base.Offset) + Offset;
      if (Position < INT64_MIN || Position > INT64_MAX)
        return false;
      bool Proven = false;
      auto It = std::lower_bound(
          AllocationOrders.begin(), AllocationOrders.end(), Base.Value,
          [](const AllocationOrder &Order, uint64_t Capture) {
            return Order.NewCapture < Capture;
          });
      for (; It != AllocationOrders.end() && It->NewCapture == Base.Value;
           ++It) {
        const auto &Fact = *It;
        if (Fact.EarlierCapture != Cell.Value)
          continue;
        const auto *Saved = findSavedAllocation(Base.Value, Fact.NewBaseOffset);
        const auto *Earlier =
            findSavedAllocation(Cell.Value, Fact.EarlierBaseOffset);
        const bool SourceFits =
            (Allocation && Allocation->BaseOffset == Fact.NewBaseOffset &&
             std::binary_search(Allocation->Captures.begin(),
                                Allocation->Captures.end(), Base.Value) &&
             Fits(static_cast<int64_t>(Position), Fact.NewBaseOffset,
                  Allocation->MinimumBytes, Width)) ||
            (Saved && Fits(static_cast<int64_t>(Position), Saved->BaseOffset,
                           Saved->MinimumBytes, Width));
        const bool EarlierFits =
            Earlier && Fits(Cell.Offset, Earlier->BaseOffset,
                            Earlier->MinimumBytes, CellWidth);
        if (SourceFits && EarlierFits) {
          Proven = true;
          break;
        }
      }
      if (!Proven)
        return false;
    }
    return true;
  }

  void rememberAllocation(SavedAllocation Saved) {
    auto It = std::lower_bound(
        SavedAllocations.begin(), SavedAllocations.end(), Saved,
        [](const SavedAllocation &Left, const SavedAllocation &Right) {
          return std::tie(Left.Capture, Left.BaseOffset) <
                 std::tie(Right.Capture, Right.BaseOffset);
        });
    if (It != SavedAllocations.end() && It->Capture == Saved.Capture &&
        It->BaseOffset == Saved.BaseOffset)
      It->MinimumBytes = std::max(It->MinimumBytes, Saved.MinimumBytes);
    else
      SavedAllocations.insert(It, Saved);
  }

  void inheritAllocations(const CompletedArrayPrefix &Before) {
    for (const auto &Saved : Before.SavedAllocations)
      rememberAllocation(Saved);
    if (Before.Allocation)
      for (uint64_t Capture : Before.Allocation->Captures)
        rememberAllocation({Capture, Before.Allocation->BaseOffset,
                            Before.Allocation->MinimumBytes});
    for (const auto &Fact : Before.AllocationOrders) {
      const auto It = std::lower_bound(AllocationOrders.begin(),
                                       AllocationOrders.end(), Fact);
      if (It == AllocationOrders.end() || *It != Fact)
        AllocationOrders.insert(It, Fact);
    }
  }

  void saveAllocation() {
    if (!Allocation)
      return;
    for (uint64_t Capture : Allocation->Captures)
      rememberAllocation(
          {Capture, Allocation->BaseOffset, Allocation->MinimumBytes});
    Allocation.reset();
  }

  void clearAllocations() {
    Allocation.reset();
    SavedAllocations.clear();
    AllocationOrders.clear();
    BoundedBelowSavedRegisters = 0;
    BoundedBelowSavedCapture = 0;
  }

  bool writeInsideAllocation(const ProvenValueSet &Bases, int64_t Offset,
                             uint64_t Width) const {
    // With a positive original count, HeapBelowArray places this allocation
    // below every record. With a zero count there are no record bytes to
    // protect; the same checked allocation may lie at the array sentinel.
    if (!HeapBelowArray || Bases.unknown() || Bases.values().empty() ||
        Width == 0)
      return false;
    for (const auto &Base : Bases.values()) {
      if (Base.ValueKind != RegisterValue::Kind::SymbolicAddress)
        return false;
      const auto Fits = [&](int64_t BaseOffset, uint64_t MinimumBytes) {
        const __int128 Position =
            static_cast<__int128>(Base.Offset) + Offset - BaseOffset;
        return Position >= 0 &&
               static_cast<unsigned __int128>(Position) <= MinimumBytes &&
               Width <= MinimumBytes - static_cast<uint64_t>(Position);
      };
      bool Covered =
          Allocation &&
          std::binary_search(Allocation->Captures.begin(),
                             Allocation->Captures.end(), Base.Value) &&
          Fits(Allocation->BaseOffset, Allocation->MinimumBytes);
      if (!Covered)
        for (const auto &Saved : SavedAllocations)
          if (Saved.Capture == Base.Value &&
              Fits(Saved.BaseOffset, Saved.MinimumBytes)) {
            Covered = true;
            break;
          }
      if (!Covered)
        return false;
    }
    return true;
  }

  /// Recover the pointer stored in a word with a live, same-object field
  /// witness. A joined pointer needs the field on every alternative.
  std::optional<ProvenValueSet>
  recordObjectBasesAt(const RegisterValue &Address) const {
    if (!HeapBelowArray)
      return std::nullopt;
    const auto &Witnesses = Cells.readValues(Address);
    const auto Head = Witnesses.singleton();
    if (isRecordHeadPointerWitness(Head) &&
        isLaterRecordMarker(Cells.readValues(Head).singleton()))
      return Witnesses;
    if (!isRecordFieldPointerWitnessSet(Witnesses))
      return std::nullopt;
    ProvenValueSet Bases;
    for (auto Field : Witnesses.values()) {
      if (!isLaterRecordMarker(Cells.readValues(Field).singleton()))
        return std::nullopt;
      Field.Offset = 0;
      if (Bases.unknown())
        Bases = Field;
      else
        Bases.join(Field);
    }
    return Bases;
  }

  /// Encode the exact field of this stored object pointer. A checked extent
  /// alone gives no initialized pointer at its last word.
  std::optional<RegisterValue>
  recordObjectField(const ProvenValueSet &Pointer) const {
    const auto Base = Pointer.singleton();
    if (!isRecordHeadPointerWitness(Base))
      return std::nullopt;
    const auto Field = memoryAddress(Base, kRecordPointerFieldOffset);
    if (!Field || !isLaterRecordMarker(Cells.readValues(*Field).singleton()))
      return std::nullopt;
    return Field;
  }

  /// Forward a field witness already selected on this path. An arbitrary
  /// object with the same shape does not need another scalar-table entry.
  std::optional<RegisterValue>
  forwardedRecordField(const ProvenValueSet &Pointer) const {
    const auto Field = recordObjectField(Pointer);
    if (!Field)
      return std::nullopt;
    bool Selected = false;
    Cells.visitCells(
        [&](const RegisterValue &Cell, const ProvenValueSet &Value) {
          if (Cell.ValueKind == RegisterValue::Kind::StackAddress &&
              Value.singleton() == *Field)
            Selected = true;
        });
    return Selected ? Field : std::nullopt;
  }

  void invalidateCheckedBoxWrite(StoredRegisterMemory &Facts, uint64_t Width,
                                 uint64_t HeapTop) const {
    // The completed parser allocated every checked account box before any
    // Allocation/SavedAllocations tracked here. A later matched downward
    // bump remains below those boxes while HeapBelowArray holds. Retain only
    // initialized-record pointers stored inside such certified later bumps;
    // an arbitrary heap marker can still alias the box write.
    Facts.invalidate(
        unsignedRangeValue({kHeapStart, HeapTop - 1}), Width,
        [&](const StoredRegisterMemory &Memory, const RegisterValue &Cell,
            unsigned CellWidth) {
          if (Cell.ValueKind != RegisterValue::Kind::SymbolicAddress ||
              CellWidth != sizeof(uint64_t))
            return false;
          const auto Marker = Memory.readValues(Cell).singleton();
          return isLaterRecordMarker(Marker) ||
                 (isInitializedRecordMarker(Marker) &&
                  writeInsideAllocation(ProvenValueSet(Cell), 0, CellWidth));
        });
  }

  bool writeWithinBoundedStack(const ProvenValueSet &Bases, int64_t Offset,
                               uint64_t Width,
                               const StoredRegisterMemory &Facts) const {
    const auto Translation = Facts.frameTranslationBound();
    if (!HeapBelowArray || !Translation || Bases.unknown() ||
        Bases.values().empty() || Width == 0)
      return false;
    return llvm::all_of(Bases.values(), [&](const RegisterValue &Base) {
      if (Base.ValueKind != RegisterValue::Kind::StackAddress)
        return false;
      const __int128 Start =
          static_cast<__int128>(Base.Value) + Base.Offset + Offset;
      const __int128 End = Start + *Translation + Width;
      return Start >= kStackStart &&
             End <= static_cast<__int128>(kStackStart) + kMemoryRegionSize;
    });
  }

  // The caller first checks that this copy cannot damage the completed
  // array. Snapshot complete pointer words before invalidating the target;
  // this also models overlapping memmove correctly. Checked box and record
  // pointer markers may be copied into a checked heap allocation, while
  // bounded allocation markers retain their stack-to-stack restriction.
  void copyPointerMarkers(const RegisterValue &Source,
                          const RegisterValue &Destination, uint64_t Bytes) {
    llvm::SmallVector<std::pair<RegisterValue, ProvenValueSet>, 4> Copied;
    if (Source.ValueKind == RegisterValue::Kind::StackAddress &&
        (Destination.ValueKind == RegisterValue::Kind::StackAddress ||
         Destination.ValueKind == RegisterValue::Kind::SymbolicAddress) &&
        Bytes >= sizeof(uint64_t) && Bytes <= kMaxModeledScratchBytes &&
        Cells.canModelRange(Source, Bytes) &&
        Cells.canModelRange(Destination, Bytes))
      for (uint64_t Offset = 0; Offset <= Bytes - sizeof(uint64_t); ++Offset) {
        const auto From = memoryAddress(Source, Offset);
        const auto To = memoryAddress(Destination, Offset);
        if (!From || !To)
          break;
        const auto &Markers = Cells.readValues(*From);
        auto Marker = Markers.singleton();
        if ((Marker.ValueKind == RegisterValue::Kind::Constant &&
             ((Marker.Value == 8 && Marker.Offset >= 0 &&
               Destination.ValueKind == RegisterValue::Kind::StackAddress) ||
              ((Marker.Value == 7 || Marker.Value == 9 || Marker.Value == 10) &&
               Marker.Offset == 0) ||
              isInitializedRecordMarker(Marker))) ||
            isRecordHeadPointerWitness(Marker) ||
            isRecordFieldPointerWitnessSet(Markers))
          Copied.emplace_back(*To, Markers);
      }
    const ProvenValueSet Target(Destination);
    const bool CurrentBump = writeInsideCurrentAllocation(Target, 0, Bytes);
    const bool LaterBump = writeInsideAllocation(Target, 0, Bytes);
    for (auto &[Address, Markers] : Copied) {
      auto Marker = Markers.singleton();
      if (isInitializedRecordMarker(Marker)) {
        Marker.Offset = LaterBump ? 1 : 0;
        Markers = Marker;
      }
    }
    const auto DisjointFromOlderRecord = [&](const StoredRegisterMemory &Facts,
                                             const RegisterValue &Cell,
                                             unsigned Width) {
      if (Width != sizeof(uint64_t) ||
          !isInitializedRecordMarker(Facts.readValues(Cell).singleton()))
        return false;
      return (CurrentBump && savedCellAboveCurrentAllocation(Cell, Width)) ||
             (LaterBump &&
              writeInLaterAllocation(Target, 0, Bytes, Cell, Width));
    };
    Cells.invalidate(Destination, Bytes, DisjointFromOlderRecord);
    for (const auto &[Address, Markers] : Copied)
      Cells.writeValues(Address, Markers, sizeof(uint64_t),
                        DisjointFromOlderRecord);
  }

  bool writeInsideCurrentAllocation(const ProvenValueSet &Bases, int64_t Offset,
                                    uint64_t Width) const {
    if (!HeapBelowArray || !Allocation || Bases.unknown() ||
        Bases.values().empty() || Width == 0)
      return false;
    for (const auto &Base : Bases.values()) {
      if (Base.ValueKind != RegisterValue::Kind::SymbolicAddress ||
          !std::binary_search(Allocation->Captures.begin(),
                              Allocation->Captures.end(), Base.Value))
        return false;
      const __int128 Position =
          static_cast<__int128>(Base.Offset) + Offset - Allocation->BaseOffset;
      if (Position < 0 ||
          static_cast<unsigned __int128>(Position) > Allocation->MinimumBytes ||
          Width > Allocation->MinimumBytes - static_cast<uint64_t>(Position))
        return false;
    }
    return true;
  }

  bool savedCellAboveCurrentAllocation(const RegisterValue &Cell,
                                       unsigned Width) const {
    if (!HeapBelowArray || !Allocation ||
        Cell.ValueKind != RegisterValue::Kind::SymbolicAddress || Width == 0 ||
        std::binary_search(Allocation->Captures.begin(),
                           Allocation->Captures.end(), Cell.Value))
      return false;
    for (const auto &Saved : SavedAllocations)
      if (Saved.Capture == Cell.Value) {
        const __int128 Position =
            static_cast<__int128>(Cell.Offset) - Saved.BaseOffset;
        // The saved extent itself proves this cell is in the older bump.
        // The newer matched downward bump ends at or below that old base.
        // A broad numeric enclosure of the capture is irrelevant here.
        if (Position >= 0 &&
            static_cast<unsigned __int128>(Position) <= Saved.MinimumBytes &&
            Width <= Saved.MinimumBytes - static_cast<uint64_t>(Position))
          return true;
      }
    return false;
  }

  bool cellInSavedAllocation(uint64_t Capture, const RegisterValue &Cell,
                             unsigned Width) const {
    if (!HeapBelowArray ||
        Cell.ValueKind != RegisterValue::Kind::SymbolicAddress ||
        Cell.Value != Capture || Width == 0)
      return false;
    for (const auto &Saved : SavedAllocations)
      if (Saved.Capture == Capture) {
        const __int128 Position =
            static_cast<__int128>(Cell.Offset) - Saved.BaseOffset;
        if (Position >= 0 &&
            static_cast<unsigned __int128>(Position) <= Saved.MinimumBytes &&
            Width <= Saved.MinimumBytes - static_cast<uint64_t>(Position))
          return true;
      }
    return false;
  }

  bool savedAllocationBelow(uint64_t NewCapture,
                            uint64_t EarlierCapture) const {
    if (!HeapBelowArray || NewCapture == EarlierCapture)
      return false;
    const auto Unique = [&](uint64_t Capture) -> const SavedAllocation * {
      const auto It = std::lower_bound(
          SavedAllocations.begin(), SavedAllocations.end(), Capture,
          [](const SavedAllocation &Part, uint64_t Value) {
            return Part.Capture < Value;
          });
      if (It == SavedAllocations.end() || It->Capture != Capture ||
          (std::next(It) != SavedAllocations.end() &&
           std::next(It)->Capture == Capture))
        return nullptr;
      return &*It;
    };
    const auto *New = Unique(NewCapture);
    const auto *Earlier = Unique(EarlierCapture);
    if (!New || !Earlier)
      return false;
    return std::binary_search(AllocationOrders.begin(), AllocationOrders.end(),
                              AllocationOrder{NewCapture, New->BaseOffset,
                                              EarlierCapture,
                                              Earlier->BaseOffset});
  }

  std::optional<uint64_t> savedBoundAboveWrite(const ProvenValueSet &Bases,
                                               uint64_t Width) const {
    if (!HeapBelowArray || Bases.unknown() || Bases.values().empty() ||
        Width == 0)
      return std::nullopt;
    for (const auto &Base : Bases.values()) {
      if (Base.ValueKind != RegisterValue::Kind::SymbolicAddress)
        return std::nullopt;
      const auto It = std::lower_bound(
          SavedAllocations.begin(), SavedAllocations.end(), Base.Value,
          [](const SavedAllocation &Part, uint64_t Capture) {
            return Part.Capture < Capture;
          });
      if (It == SavedAllocations.end() || It->Capture != Base.Value ||
          (std::next(It) != SavedAllocations.end() &&
           std::next(It)->Capture == Base.Value))
        return std::nullopt;
      const __int128 Position =
          static_cast<__int128>(Base.Offset) - It->BaseOffset;
      if (Position < 0 || It->MinimumBytes < Width ||
          static_cast<unsigned __int128>(Position) > It->MinimumBytes - Width)
        return std::nullopt;
    }
    std::optional<uint64_t> Best;
    for (const auto &Saved : SavedAllocations) {
      if (Saved.Capture > INT64_MAX || Saved.MinimumBytes < sizeof(uint64_t) ||
          !llvm::all_of(
              Bases.values(),
              [&](const RegisterValue &Base) {
                return savedAllocationBelow(Base.Value, Saved.Capture);
              }))
        continue;
      if (!Best || savedAllocationBelow(Saved.Capture, *Best))
        Best = Saved.Capture;
    }
    return Best;
  }

  bool writeBelowSavedAllocationCell(uint64_t BoundCapture,
                                     const RegisterValue &Cell,
                                     unsigned Width) const {
    if (!HeapBelowArray ||
        Cell.ValueKind != RegisterValue::Kind::SymbolicAddress || !Width)
      return false;
    const auto Fits = [&](const SavedAllocation &Saved) {
      const __int128 Position =
          static_cast<__int128>(Cell.Offset) - Saved.BaseOffset;
      return Position >= 0 && Saved.MinimumBytes >= Width &&
             static_cast<unsigned __int128>(Position) <=
                 Saved.MinimumBytes - Width;
    };
    const SavedAllocation *Bound = nullptr;
    for (const auto &Saved : SavedAllocations)
      if (Saved.Capture == BoundCapture) {
        if (Bound)
          return false;
        Bound = &Saved;
      }
    if (!Bound)
      return false;
    if (Cell.Value == BoundCapture)
      return Fits(*Bound);
    for (const auto &Fact : AllocationOrders)
      if (Fact.NewCapture == BoundCapture &&
          Fact.NewBaseOffset == Bound->BaseOffset &&
          Fact.EarlierCapture == Cell.Value)
        for (const auto &Saved : SavedAllocations)
          if (Saved.Capture == Cell.Value &&
              Saved.BaseOffset == Fact.EarlierBaseOffset && Fits(Saved))
            return true;
    return false;
  }

  bool writeBeforeArray(const ProvenValueSet &Bases, int64_t Offset,
                        uint64_t Width, const StoredRegisterMemory &Facts,
                        uint64_t HeapTop) const {
    if (!HeapBelowArray || !HeapFence || Bases.unknown() ||
        Bases.values().empty() || Width == 0)
      return false;
    for (const auto &Base : Bases.values()) {
      const auto Range = Facts.valueRange(Base);
      const auto Difference = Facts.capturedDifference(Base, *HeapFence);
      if (Base.ValueKind != RegisterValue::Kind::SymbolicAddress || !Range ||
          Range->Lower > Range->Upper || !Difference ||
          Difference->Lower > Difference->Upper ||
          Difference->Lower < (uint64_t{1} << 63) ||
          Difference->Upper < (uint64_t{1} << 63) ||
          static_cast<__int128>(Range->Lower) + Offset <
              kHeapStart + sizeof(uint64_t) ||
          static_cast<__int128>(Range->Upper) + Offset + Width > HeapTop ||
          static_cast<__int128>(Offset) + Width >
              uint64_t{0} - Difference->Upper)
        return false;
    }
    // Every write ends at or below the old cursor, and the old cursor is at
    // or below A. This also covers a previous checked allocation after a
    // later bump replaced the single current-allocation certificate.
    return true;
  }

  RegisterValue countCell() const {
    // Every construction of the pair checked both complete word addresses.
    return *memoryAddress(ArraySource, sizeof(uint64_t));
  }

  std::optional<RegisterValue> iteratorCell(int64_t Offset = 0) const {
    if (!Iterator)
      return std::nullopt;
    return memoryAddress(ArraySource, int64_t{Iterator->CursorOffset} + Offset);
  }

  bool hasIteratorCells() const {
    if (!Iterator)
      return false;
    const auto CursorCell = iteratorCell();
    const auto RemainingCell = iteratorCell(8);
    return CursorCell && RemainingCell &&
           Cells.readValues(*CursorCell).singleton() ==
               RegisterValue{RegisterValue::Kind::Constant, 5, 0} &&
           Cells.readValues(*RemainingCell).singleton() ==
               RegisterValue{RegisterValue::Kind::Constant, 6, 0};
  }

  void selectIteratorNonempty(unsigned GuardRegister) {
    if (!Iterator ||
        !(Iterator->RemainingRegisters & registerBit(GuardRegister)))
      return;
    // The old record precedes the newly stored cursor. A nonzero remaining
    // guard proves the new cursor still names a record, even if later code
    // overwrites the iterator cells.
    if (!Iterator->AtStart && !Iterator->CursorStored &&
        !Iterator->RemainingStored && hasIteratorCells()) {
      NextRecordRegisters |= Iterator->PreviousRecordRegisters;
      Iterator->CanSkipNext = true;
    }
    Iterator->selectNonempty();
  }

  void pruneIterator() {
    if (Iterator && !hasIteratorCells())
      Iterator.reset();
  }

  // Seed i=0 only from adjacent copies of this completed base and count.
  void trackIteratorCount(const RegisterValue &Address) {
    if (Address.ValueKind != RegisterValue::Kind::StackAddress ||
        Cells.readValues(Address).singleton() !=
            RegisterValue{RegisterValue::Kind::Constant, 4, 0})
      return;
    const auto Cursor = memoryAddress(Address, -8);
    const auto Source = memoryAddress(ArraySource);
    if (!Cursor || !Source ||
        Source->ValueKind != RegisterValue::Kind::StackAddress ||
        Cells.readValues(*Cursor).singleton() !=
            RegisterValue{RegisterValue::Kind::Constant, 3, 0})
      return;
    const auto Delta = std::bit_cast<int64_t>(Cursor->Value - Source->Value);
    if (!llvm::isInt<32>(Delta))
      return;
    Iterator.emplace();
    Iterator->CursorOffset = static_cast<int32_t>(Delta);
    Cells.writeValues(*Cursor,
                      RegisterValue{RegisterValue::Kind::Constant, 5, 0});
    Cells.writeValues(Address,
                      RegisterValue{RegisterValue::Kind::Constant, 6, 0});
    pruneIterator();
  }

  // An exact full-width store of the checked next value reinstalls its
  // marker after ordinary byte invalidation. Unknown or mismatched writes
  // leave the marker invalidated.
  std::optional<RegisterValue>
  iteratorStore(const std::optional<RegisterValue> &Destination,
                uint16_t Sources) const {
    if (!Destination || !Iterator || !Iterator->Nonempty)
      return std::nullopt;
    if (!Iterator->CursorStored && Destination == iteratorCell() &&
        (Iterator->AdvancedCursorRegisters & Sources))
      return RegisterValue{RegisterValue::Kind::Constant, 5, 0};
    if (!Iterator->RemainingStored && Destination == iteratorCell(8) &&
        (Iterator->DecrementedRemainingRegisters & Sources))
      return RegisterValue{RegisterValue::Kind::Constant, 6, 0};
    return std::nullopt;
  }

  void finishIteratorStore(const std::optional<RegisterValue> &Marker) {
    if (Iterator && Marker) {
      const bool WasAtStart = Iterator->AtStart;
      Iterator->finishStores(Marker->Value == 5, Marker->Value == 6);
      // Completing one guarded advance proves that the original array had
      // at least one record, even after the remaining count reaches zero.
      if (WasAtStart && !Iterator->AtStart)
        NonemptyOriginalCount = true;
    }
  }

  void forgetRegisters(uint16_t Written) {
    ArrayRegisters &= ~Written;
    CountRegisters &= ~Written;
    NextRecordRegisters &= ~Written;
    InitializedRecordRegisters &= ~Written;
    FirstBoxRegisters &= ~Written;
    FirstBoxTailRegisters &= ~Written;
    SecondBoxRegisters &= ~Written;
    SecondBoxBorrowRegisters &= ~Written;
    BoundedAllocationRegisters &= ~Written;
    BoundedBelowSavedRegisters &= ~Written;
    if (Allocation)
      Allocation->RequestCarriers &= ~Written;
    if (!BoundedBelowSavedRegisters)
      BoundedBelowSavedCapture = 0;
    if (Iterator)
      Iterator->forgetRegisters(Written);
  }

  void restoreUnchangedSavedRegisters(const CompletedArrayPrefix &Before,
                                      uint16_t Saved) {
    ArrayRegisters |= Before.ArrayRegisters & Saved;
    CountRegisters |= Before.CountRegisters & Saved;
    NextRecordRegisters |= Before.NextRecordRegisters & Saved;
    InitializedRecordRegisters |= Before.InitializedRecordRegisters & Saved;
    FirstBoxRegisters |= Before.FirstBoxRegisters & Saved;
    FirstBoxTailRegisters |= Before.FirstBoxTailRegisters & Saved;
    SecondBoxRegisters |= Before.SecondBoxRegisters & Saved;
    SecondBoxBorrowRegisters |= Before.SecondBoxBorrowRegisters & Saved;
    BoundedAllocationRegisters |= Before.BoundedAllocationRegisters & Saved;
    if (!BoundedBelowSavedCapture ||
        BoundedBelowSavedCapture == Before.BoundedBelowSavedCapture) {
      BoundedBelowSavedCapture = Before.BoundedBelowSavedCapture;
      BoundedBelowSavedRegisters |= Before.BoundedBelowSavedRegisters & Saved;
    }
    if (Before.Iterator && Iterator &&
        Before.Iterator->CursorOffset == Iterator->CursorOffset &&
        hasIteratorCells())
      Iterator->CurrentRecordRegisters |=
          Before.Iterator->CurrentRecordRegisters & Saved;
  }

  void meet(const CompletedArrayPrefix &Other,
            llvm::ArrayRef<uint64_t> DefinedCaptures,
            llvm::ArrayRef<uint64_t> OtherDefinedCaptures) {
    const auto AllAllocations = [](const CompletedArrayPrefix &Prefix) {
      auto All = Prefix.SavedAllocations;
      if (Prefix.Allocation)
        for (uint64_t Capture : Prefix.Allocation->Captures)
          All.push_back({Capture, Prefix.Allocation->BaseOffset,
                         Prefix.Allocation->MinimumBytes});
      std::sort(All.begin(), All.end(),
                [](const SavedAllocation &Left, const SavedAllocation &Right) {
                  return std::tie(Left.Capture, Left.BaseOffset) <
                         std::tie(Right.Capture, Right.BaseOffset);
                });
      auto Out = All.begin();
      for (auto It = All.begin(); It != All.end(); ++It)
        if (Out != All.begin() && (Out - 1)->Capture == It->Capture &&
            (Out - 1)->BaseOffset == It->BaseOffset)
          (Out - 1)->MinimumBytes =
              std::max((Out - 1)->MinimumBytes, It->MinimumBytes);
        else
          *Out++ = *It;
      All.erase(Out, All.end());
      return All;
    };
    const auto LeftAllocations = AllAllocations(*this);
    const auto RightAllocations = AllAllocations(Other);
    std::vector<SavedAllocation> SharedAllocations;
    for (const auto &Left : LeftAllocations) {
      const auto It = std::lower_bound(
          RightAllocations.begin(), RightAllocations.end(), Left,
          [](const SavedAllocation &First, const SavedAllocation &Second) {
            return std::tie(First.Capture, First.BaseOffset) <
                   std::tie(Second.Capture, Second.BaseOffset);
          });
      if (It != RightAllocations.end() && It->Capture == Left.Capture &&
          It->BaseOffset == Left.BaseOffset)
        SharedAllocations.push_back(
            {Left.Capture, Left.BaseOffset,
             std::min(Left.MinimumBytes, It->MinimumBytes)});
      else if (!std::binary_search(OtherDefinedCaptures.begin(),
                                   OtherDefinedCaptures.end(), Left.Capture))
        // A fresh capture absent from the other path can keep its own
        // conditional allocation fact, just like its defined object fields.
        SharedAllocations.push_back(Left);
    }
    for (const auto &Right : RightAllocations) {
      const auto It = std::lower_bound(
          LeftAllocations.begin(), LeftAllocations.end(), Right,
          [](const SavedAllocation &First, const SavedAllocation &Second) {
            return std::tie(First.Capture, First.BaseOffset) <
                   std::tie(Second.Capture, Second.BaseOffset);
          });
      if ((It == LeftAllocations.end() || It->Capture != Right.Capture ||
           It->BaseOffset != Right.BaseOffset) &&
          !std::binary_search(DefinedCaptures.begin(), DefinedCaptures.end(),
                              Right.Capture))
        SharedAllocations.push_back(Right);
    }
    std::sort(SharedAllocations.begin(), SharedAllocations.end(),
              [](const SavedAllocation &Left, const SavedAllocation &Right) {
                return std::tie(Left.Capture, Left.BaseOffset) <
                       std::tie(Right.Capture, Right.BaseOffset);
              });
    // Distinct bumps can share a checked older bound. Recover that bound only
    // when both path-local allocation orders place their marked pointers
    // below it; otherwise keep the common 64-byte extent without an anchor.
    const auto CommonBound = [&](const RegisterValue &, uint64_t Left,
                                 uint64_t Right) -> uint64_t {
      if (!Left || !Right || !HeapBelowArray || !Other.HeapBelowArray)
        return 0;
      uint64_t Best = 0;
      for (const auto &Saved : SharedAllocations) {
        const uint64_t Candidate = Saved.Capture;
        if (Candidate > INT64_MAX ||
            !(Left == Candidate || savedAllocationBelow(Left, Candidate)) ||
            !(Right == Candidate ||
              Other.savedAllocationBelow(Right, Candidate)))
          continue;
        if (!Best || (savedAllocationBelow(Candidate, Best) &&
                      Other.savedAllocationBelow(Candidate, Best)))
          Best = Candidate;
      }
      return Best;
    };
    StoredRegisterMemory FreshCells;
    const auto PreserveFreshCells = [&](const StoredRegisterMemory &Source,
                                        llvm::ArrayRef<uint64_t> Present,
                                        llvm::ArrayRef<uint64_t> Absent) {
      FreshCells.includeCells(Source, [&](const RegisterValue &Address) {
        return Address.ValueKind == RegisterValue::Kind::SymbolicAddress &&
               std::binary_search(Present.begin(), Present.end(),
                                  Address.Value) &&
               !std::binary_search(Absent.begin(), Absent.end(), Address.Value);
      });
    };
    PreserveFreshCells(Cells, DefinedCaptures, OtherDefinedCaptures);
    PreserveFreshCells(Other.Cells, OtherDefinedCaptures, DefinedCaptures);
    meetBoundedAllocationMarkers(Cells, Other.Cells, CommonBound);
    // The other path cannot refer to a capture that it did not define.
    // Preserve that capture's cells along with its conditional allocation;
    // shared capture identities still require the ordinary marker meet.
    Cells.includeCells(FreshCells, [](const RegisterValue &) { return true; });
    std::vector<uint64_t> SharedArrayBases;
    for (uint64_t Capture : NonemptyArrayBases)
      if (std::binary_search(Other.NonemptyArrayBases.begin(),
                             Other.NonemptyArrayBases.end(), Capture) ||
          !std::binary_search(OtherDefinedCaptures.begin(),
                              OtherDefinedCaptures.end(), Capture))
        SharedArrayBases.push_back(Capture);
    for (uint64_t Capture : Other.NonemptyArrayBases)
      if (!std::binary_search(NonemptyArrayBases.begin(),
                              NonemptyArrayBases.end(), Capture) &&
          !std::binary_search(DefinedCaptures.begin(), DefinedCaptures.end(),
                              Capture))
        SharedArrayBases.push_back(Capture);
    std::sort(SharedArrayBases.begin(), SharedArrayBases.end());
    NonemptyArrayBases = std::move(SharedArrayBases);
    ArrayRegisters &= Other.ArrayRegisters;
    CountRegisters &= Other.CountRegisters;
    NextRecordRegisters &= Other.NextRecordRegisters;
    InitializedRecordRegisters &= Other.InitializedRecordRegisters;
    NonemptyOriginalCount &= Other.NonemptyOriginalCount;
    BoxFields &= Other.BoxFields;
    KeyPointerFields &= Other.KeyPointerFields;
    BooleanFields &= Other.BooleanFields;
    HeapBelowArray &= Other.HeapBelowArray;
    if (!HeapBelowArray || HeapFence != Other.HeapFence)
      HeapFence.reset();
    FirstBoxRegisters &= Other.FirstBoxRegisters;
    FirstBoxTailRegisters &= Other.FirstBoxTailRegisters;
    SecondBoxRegisters &= Other.SecondBoxRegisters;
    SecondBoxBorrowRegisters &= Other.SecondBoxBorrowRegisters;
    BoundedAllocationRegisters &= Other.BoundedAllocationRegisters;
    if (BoundedBelowSavedCapture == Other.BoundedBelowSavedCapture)
      BoundedBelowSavedRegisters &= Other.BoundedBelowSavedRegisters;
    else
      BoundedBelowSavedRegisters = 0;
    if (!BoundedBelowSavedRegisters)
      BoundedBelowSavedCapture = 0;
    if (Iterator && Other.Iterator &&
        Iterator->CursorOffset == Other.Iterator->CursorOffset &&
        Iterator->CursorStored == Other.Iterator->CursorStored &&
        Iterator->RemainingStored == Other.Iterator->RemainingStored)
      Iterator->meet(*Other.Iterator);
    else
      Iterator.reset();
    if (Allocation && Other.Allocation &&
        Allocation->BaseOffset == Other.Allocation->BaseOffset) {
      auto &Captures = Allocation->Captures;
      const auto &OtherCaptures = Other.Allocation->Captures;
      std::erase_if(Captures, [&](uint64_t Capture) {
        return std::find(OtherCaptures.begin(), OtherCaptures.end(), Capture) ==
               OtherCaptures.end();
      });
      if (Captures.empty()) {
        Allocation.reset();
      } else {
        Allocation->MinimumBytes =
            std::min(Allocation->MinimumBytes, Other.Allocation->MinimumBytes);
        if (Allocation->RequestStride == Other.Allocation->RequestStride)
          Allocation->RequestCarriers &= Other.Allocation->RequestCarriers;
        else {
          Allocation->RequestStride = 0;
          Allocation->RequestCarriers = 0;
        }
      }
    } else {
      Allocation.reset();
    }
    SavedAllocations = std::move(SharedAllocations);
    if (Allocation)
      std::erase_if(SavedAllocations, [&](const SavedAllocation &Saved) {
        return Saved.BaseOffset == Allocation->BaseOffset &&
               std::binary_search(Allocation->Captures.begin(),
                                  Allocation->Captures.end(), Saved.Capture);
      });
    std::vector<AllocationOrder> SharedOrders;
    auto Left = AllocationOrders.begin();
    auto Right = Other.AllocationOrders.begin();
    while (Left != AllocationOrders.end() ||
           Right != Other.AllocationOrders.end()) {
      if (Right == Other.AllocationOrders.end() ||
          (Left != AllocationOrders.end() && *Left < *Right)) {
        if (!std::binary_search(OtherDefinedCaptures.begin(),
                                OtherDefinedCaptures.end(), Left->NewCapture))
          SharedOrders.push_back(*Left);
        ++Left;
      } else if (Left == AllocationOrders.end() || *Right < *Left) {
        if (!std::binary_search(DefinedCaptures.begin(), DefinedCaptures.end(),
                                Right->NewCapture))
          SharedOrders.push_back(*Right);
        ++Right;
      } else {
        SharedOrders.push_back(*Left++);
        ++Right;
      }
    }
    AllocationOrders = std::move(SharedOrders);
    if (!HeapBelowArray)
      clearAllocations();
    else
      pruneAllocationOrders();
    pruneIterator();
  }

  bool operator==(const CompletedArrayPrefix &) const = default;
};

} // namespace neverd::sbf::callx_detail

#endif // NEVERD_LIB_SBF_ANALYSIS_SBFCOMPLETEDACCOUNTARRAY_H

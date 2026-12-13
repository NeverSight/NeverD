//===- SBFDataflow.cpp - Solana SBF address and memory model --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The address a tracked register value denotes, which addresses belong to a
/// program's own frame and heap, and the byte-run model that records what a
/// program has provably written into them.
///
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFDataflow.h"

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/runtime/SBFVMConfig.h"

#include "llvm/IR/ConstantRange.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::sbf {

RegisterState programEntryRegisterFacts(const SBFProgram &Program) {
  RegisterState State{};
  State[kFramePointerRegister] = {
      RegisterValue::Kind::StackAddress,
      initialFramePointer(Program.Low.TheVersion, Program.Config), 0};
  State[kFirstArgumentRegister] = {RegisterValue::Kind::Constant, kInputStart,
                                   0};
  State[kInstructionDataRegister] =
      hasFeature(Program.ActiveRuntimeFeatures,
                 RuntimeFeature::InstructionDataPointer)
          ? RegisterValue{RegisterValue::Kind::InstructionDataAddress, 0, 0}
          : RegisterValue{RegisterValue::Kind::Constant, 0, 0};
  return State;
}

void pushAbstractFrame(RegisterState &State, const SBFProgram &Program) {
  if (versionHasFeature(Program.Low.TheVersion,
                        VersionFeature::ManualStackFrames))
    return;
  RegisterValue &Frame = State[kFramePointerRegister];
  const uint64_t Stride =
      automaticFrameStride(Program.Low.TheVersion, Program.Config);
  if (Frame.ValueKind == RegisterValue::Kind::Constant) {
    Frame.Value += Stride;
  } else if (Frame.ValueKind == RegisterValue::Kind::StackAddress) {
    int64_t Offset;
    if (llvm::AddOverflow(Frame.Offset, static_cast<int64_t>(Stride), Offset))
      Frame = {};
    else
      Frame.Offset = Offset;
  } else {
    Frame = {};
  }
}

std::optional<va_t> effectiveAddress(const RegisterValue &Base,
                                     int64_t Displacement) {
  switch (Base.ValueKind) {
  case RegisterValue::Kind::Unknown:
  case RegisterValue::Kind::UnsignedRange:
  case RegisterValue::Kind::SymbolicAddress:
    return std::nullopt;
  case RegisterValue::Kind::Constant:
    return Base.Value + static_cast<uint64_t>(Displacement);
  case RegisterValue::Kind::StackAddress:
  case RegisterValue::Kind::RodataAddress:
    return Base.Value + static_cast<uint64_t>(Base.Offset) +
           static_cast<uint64_t>(Displacement);
  case RegisterValue::Kind::InstructionDataAddress:
    // The base depends on how many accounts the transaction passed and how
    // long each one's data is, none of which the program file says. Tracking
    // the displacement is still worth doing — it is how a discriminator read
    // is recognized — but naming an address would be naming a guess.
    return std::nullopt;
  }
  return std::nullopt;
}

RegisterValue unsignedRangeValue(UnsignedValueRange Range) {
  if (Range.Lower == Range.Upper)
    return {RegisterValue::Kind::Constant, Range.Lower, 0};
  if (Range.Lower == 0 && Range.Upper == UINT64_MAX)
    return {};
  return {RegisterValue::Kind::UnsignedRange, Range.Lower,
          std::bit_cast<int64_t>(Range.Upper)};
}

std::optional<UnsignedValueRange>
unsignedValueRange(const RegisterValue &Value,
                   const SymbolicAddressSpace *Addresses) {
  if (Value.ValueKind == RegisterValue::Kind::Constant)
    return UnsignedValueRange{Value.Value, Value.Value};
  if (Value.ValueKind == RegisterValue::Kind::UnsignedRange)
    return UnsignedValueRange{Value.Value,
                              std::bit_cast<uint64_t>(Value.Offset)};
  if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress || !Addresses)
    return std::nullopt;
  const auto Range = (*Addresses)[Value.Value];
  const auto Delta = static_cast<uint64_t>(Value.Offset);
  if ((Value.Offset >= 0 && Delta <= UINT64_MAX - Range.Upper) ||
      (Value.Offset < 0 && uint64_t{0} - Delta <= Range.Lower))
    return UnsignedValueRange{Range.Lower + Delta, Range.Upper + Delta};
  return std::nullopt;
}

std::optional<UnsignedValueRange>
addressValueRange(const RegisterValue &Value,
                  const SymbolicAddressSpace *Addresses) {
  if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress)
    return unsignedValueRange(Value, Addresses);
  if (!Addresses)
    return std::nullopt;
  const auto Bounds = (*Addresses)[Value.Value];
  return UnsignedValueRange{Bounds.Lower + static_cast<uint64_t>(Value.Offset),
                            Bounds.Upper + static_cast<uint64_t>(Value.Offset)};
}

std::optional<RegisterValue> memoryAddress(const RegisterValue &Base,
                                           int64_t Displacement) {
  if (Base.ValueKind == RegisterValue::Kind::SymbolicAddress) {
    int64_t Offset;
    if (llvm::AddOverflow(Base.Offset, Displacement, Offset))
      return std::nullopt;
    return RegisterValue{Base.ValueKind, Base.Value, Offset};
  }
  const auto Number = effectiveAddress(Base, Displacement);
  if (!Number)
    return std::nullopt;
  return RegisterValue{Base.ValueKind == RegisterValue::Kind::StackAddress
                           ? RegisterValue::Kind::StackAddress
                           : RegisterValue::Kind::Constant,
                       *Number, 0};
}

bool isScratchRange(va_t Address, uint64_t Size) {
  const auto IsWithin = [Address, Size](va_t RegionStart) {
    if (Address < RegionStart)
      return false;
    const uint64_t Offset = Address - RegionStart;
    return Offset < kMemoryRegionSize && Size <= kMemoryRegionSize - Offset;
  };
  return IsWithin(kStackStart) || IsWithin(kHeapStart);
}

bool isScratchAddress(va_t Address) {
  return isScratchRange(Address, /*Size=*/1);
}

//===----------------------------------------------------------------------===//
// MemoryModel
//===----------------------------------------------------------------------===//
void MemoryModel::clear() {
  Runs.clear();
  TrackedBytes = 0;
}

uint64_t MemoryModel::retainedByteEstimate() const {
  if (Runs.empty())
    return 0;

  // A std::map node owns its value plus parent/left/right links and balancing
  // metadata. Pointer-width charges conservatively cover those fields plus
  // allocator bookkeeping on the supported standard libraries; vector
  // capacity accounts for bytes reserved beyond its current logical size.
  constexpr uint64_t OrderedNodeLinkAndTagWords = 4;
  constexpr uint64_t AllocatorBookkeepingWords = 2;
  constexpr uint64_t OrderedNodeOverhead =
      (OrderedNodeLinkAndTagWords + AllocatorBookkeepingWords) * sizeof(void *);
  uint64_t Bytes = sizeof(*this);
  for (const auto &[Address, Run] : Runs) {
    (void)Address;
    Bytes += sizeof(decltype(Runs)::value_type) + OrderedNodeOverhead;
    Bytes += Run.capacity() * sizeof(uint8_t);
  }
  return Bytes;
}

void MemoryModel::invalidate(va_t Address, uint64_t Size) {
  if (Size == 0 || Runs.empty())
    return;
  // A counted syscall can receive the full register width as its length.
  // Once the half-open end cannot be represented, there is no sound finite
  // interval to retain: conservatively forget every scratch fact instead of
  // letting the wrapped end make the write look empty.
  if (Size > std::numeric_limits<va_t>::max() - Address) {
    clear();
    return;
  }
  const va_t End = Address + Size;

  auto It = Runs.upper_bound(Address);
  if (It != Runs.begin())
    --It;
  while (It != Runs.end() && It->first < End) {
    const va_t Start = It->first;
    const uint64_t Length = It->second.size();
    if (Start + Length <= Address) {
      ++It;
      continue;
    }

    std::vector<uint8_t> Head;
    if (Start < Address)
      Head.assign(It->second.begin(),
                  It->second.begin() + static_cast<ptrdiff_t>(Address - Start));
    std::vector<uint8_t> Tail;
    if (Start + Length > End)
      Tail.assign(It->second.begin() + static_cast<ptrdiff_t>(End - Start),
                  It->second.end());

    TrackedBytes -= Length;
    It = Runs.erase(It);
    if (!Head.empty()) {
      TrackedBytes += Head.size();
      Runs.emplace(Start, std::move(Head));
    }
    if (!Tail.empty()) {
      TrackedBytes += Tail.size();
      Runs.emplace(End, std::move(Tail));
    }
  }
}

void MemoryModel::invalidateFrom(va_t Address) {
  // A buffer never crosses a VM region boundary, so a write of unproven length
  // starting here reaches no further than the end of its own region.
  const va_t RegionEnd = (Address / kMemoryRegionSize + 1) * kMemoryRegionSize;
  invalidate(Address, RegionEnd - Address);
}

void MemoryModel::write(va_t Address, llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.empty())
    return;
  invalidate(Address, Bytes.size());
  // Past the budget the model stops describing new bytes rather than dropping
  // what it already proved, so a store loop degrades into silence.
  if (TrackedBytes + Bytes.size() > kMaxModeledScratchBytes)
    return;

  std::vector<uint8_t> Run(Bytes.begin(), Bytes.end());
  va_t Start = Address;

  auto After = Runs.upper_bound(Address);
  if (After != Runs.begin()) {
    auto Before = std::prev(After);
    if (Before->first + Before->second.size() == Address) {
      Start = Before->first;
      std::vector<uint8_t> Merged = std::move(Before->second);
      Merged.insert(Merged.end(), Run.begin(), Run.end());
      Run = std::move(Merged);
      Runs.erase(Before);
    }
  }
  if (auto Next = Runs.find(Address + Bytes.size()); Next != Runs.end()) {
    Run.insert(Run.end(), Next->second.begin(), Next->second.end());
    Runs.erase(Next);
  }

  TrackedBytes += Bytes.size();
  Runs.insert_or_assign(Start, std::move(Run));
}

llvm::ArrayRef<uint8_t> MemoryModel::read(va_t Address, uint64_t Size) const {
  if (Size == 0 || Runs.empty())
    return {};
  auto It = Runs.upper_bound(Address);
  if (It == Runs.begin())
    return {};
  --It;
  const uint64_t Offset = Address - It->first;
  const std::vector<uint8_t> &Bytes = It->second;
  if (Offset > Bytes.size() || Size > Bytes.size() - Offset)
    return {};
  return llvm::ArrayRef(Bytes).slice(Offset, Size);
}

std::optional<uint64_t> MemoryModel::readWord(va_t Address) const {
  const llvm::ArrayRef<uint8_t> Bytes = read(Address, sizeof(uint64_t));
  if (Bytes.empty())
    return std::nullopt;
  return llvm::support::endian::read64le(Bytes.data());
}

void MemoryModel::meet(const MemoryModel &Other) {
  MemoryModel Agreed;
  for (const auto &[Start, Bytes] : Runs) {
    std::vector<uint8_t> Span;
    va_t SpanStart = Start;
    for (size_t Index = 0; Index < Bytes.size(); ++Index) {
      const llvm::ArrayRef<uint8_t> Byte = Other.read(Start + Index, 1);
      if (!Byte.empty() && Byte.front() == Bytes[Index]) {
        if (Span.empty())
          SpanStart = Start + Index;
        Span.push_back(Bytes[Index]);
        continue;
      }
      if (!Span.empty()) {
        Agreed.write(SpanStart, Span);
        Span.clear();
      }
    }
    if (!Span.empty())
      Agreed.write(SpanStart, Span);
  }
  *this = std::move(Agreed);
}

bool MemoryModel::operator==(const MemoryModel &Other) const {
  return Runs == Other.Runs;
}

ProvenValueSet::ProvenValueSet(const RegisterValue &Value) {
  if (Value.ValueKind != RegisterValue::Kind::Unknown)
    Values.push_back(Value);
}

RegisterValue ProvenValueSet::singleton() const {
  return Values.size() == 1 ? Values.front() : RegisterValue{};
}

void ProvenValueSet::join(const ProvenValueSet &Other,
                          const SymbolicAddressSpace *Addresses) {
  if (unknown() || Other.unknown()) {
    Values.clear();
    return;
  }
  llvm::SmallVector<RegisterValue, 2 * kCallXContextValueAlternatives> Joined(
      Values.begin(), Values.end());
  Joined.append(Other.Values.begin(), Other.Values.end());
  // A literal, narrower range or bounded capture covered by a range adds no
  // alternative. Remove it before enforcing the disjunction limit or capturing
  // a returned address: otherwise one runtime pointer acquires redundant alias
  // carriers. Frame coordinates cannot be covered by numeric intervals. Once a
  // capture has widened, rejoining a covered identity must not oscillate the
  // state.
  const auto CoveredNumericValue = [&](const RegisterValue &Value) {
    if (Value.ValueKind != RegisterValue::Kind::Constant &&
        Value.ValueKind != RegisterValue::Kind::UnsignedRange &&
        Value.ValueKind != RegisterValue::Kind::SymbolicAddress)
      return false;
    const auto Candidate = unsignedValueRange(Value, Addresses);
    if (!Candidate)
      return false;
    const auto CandidateRange =
        llvm::ConstantRange::getNonEmpty(llvm::APInt(64, Candidate->Lower),
                                         llvm::APInt(64, Candidate->Upper + 1));
    return std::any_of(Joined.begin(), Joined.end(), [&](const auto &Range) {
      // Equal ranges deduplicate below; neither may erase the other here.
      if (Range.ValueKind != RegisterValue::Kind::UnsignedRange ||
          Range == Value)
        return false;
      const auto Bounds = *unsignedValueRange(Range);
      return llvm::ConstantRange::getNonEmpty(llvm::APInt(64, Bounds.Lower),
                                              llvm::APInt(64, Bounds.Upper + 1))
          .contains(CandidateRange);
    });
  };
  const auto RetainAlternatives = [&] {
    Values.clear();
    for (const auto &Value : Joined)
      if (!CoveredNumericValue(Value) &&
          std::find(Values.begin(), Values.end(), Value) == Values.end()) {
        if (Values.size() == kCallXContextValueAlternatives)
          return false;
        Values.push_back(Value);
      }
    return true;
  };
  const auto RetainHeapBounds = [&] {
    if (!std::all_of(Joined.begin(), Joined.end(), [](const auto &Value) {
          return Value.ValueKind == RegisterValue::Kind::Constant &&
                 Value.Value >= kHeapStart &&
                 Value.Value < kHeapStart + kMemoryRegionSize;
        }))
      return false;
    const auto [Lower, Upper] = std::minmax_element(
        Joined.begin(), Joined.end(),
        [](const auto &L, const auto &R) { return L.Value < R.Value; });
    const auto Range = unsignedRangeValue({Lower->Value, Upper->Value});
    Values.clear();
    if (Range.ValueKind != RegisterValue::Kind::Unknown)
      Values.push_back(Range);
    return true;
  };
  if (!RetainAlternatives()) {
    // A complete set inside the heap address region can lose its disjunction
    // while retaining numeric bounds. Match the contextual heap-bound domain;
    // ordinary integers and code addresses still widen to unknown. Do not
    // merge growing intervals or start another integer-range fixed point.
    if (RetainHeapBounds())
      return;
    if (!Addresses) {
      Values.clear();
      return;
    }
    // More captured identities can still describe the same bounded numeric
    // alternatives. Widen only after the exact disjunction overflows; never
    // turn frame coordinates into numbers or infer separation from capture IDs.
    for (auto &Value : Joined) {
      if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress)
        continue;
      const auto Range = unsignedValueRange(Value, Addresses);
      if (!Range || (Value = unsignedRangeValue(*Range)).ValueKind ==
                        RegisterValue::Kind::Unknown) {
        Values.clear();
        return;
      }
    }
    if (!RetainAlternatives() && !RetainHeapBounds()) {
      Values.clear();
      return;
    }
  }
  std::sort(Values.begin(), Values.end(), [](const auto &L, const auto &R) {
    if (L.ValueKind != R.ValueKind)
      return L.ValueKind < R.ValueKind;
    if (L.Value != R.Value)
      return L.Value < R.Value;
    return L.Offset < R.Offset;
  });
}

void ProvenValueSet::profile(llvm::FoldingSetNodeID &ID) const {
  ID.AddInteger(Values.size());
  for (const auto &Value : Values) {
    ID.AddInteger(static_cast<unsigned>(Value.ValueKind));
    ID.AddInteger(Value.Value);
    ID.AddInteger(static_cast<uint64_t>(Value.Offset));
  }
}

uint64_t ProvenValueSet::allocatedBytes() const {
  return Values.capacity() > 1 ? Values.capacity() * sizeof(RegisterValue) : 0;
}

ProvenValueSet truncateStoredValue(const ProvenValueSet &Value,
                                   uint64_t ByteWidth) {
  if (ByteWidth == sizeof(uint64_t))
    return Value;
  if (ByteWidth != 1 && ByteWidth != 2 && ByteWidth != 4)
    return {};
  std::optional<ProvenValueSet> Result;
  for (auto Alternative : Value.values()) {
    const uint64_t Mask = (uint64_t{1} << (ByteWidth * kBitsPerByte)) - 1;
    if (Alternative.ValueKind == RegisterValue::Kind::Constant) {
      Alternative.Value &= Mask;
    } else if (Alternative.ValueKind == RegisterValue::Kind::UnsignedRange) {
      const auto Bounds = *unsignedValueRange(Alternative);
      if (Bounds.Lower > Bounds.Upper || Bounds.Upper > Mask)
        return {};
    } else {
      return {};
    }
    if (!Result)
      Result = Alternative;
    else
      Result->join(Alternative);
  }
  return Result.value_or(ProvenValueSet{});
}

namespace {
RegisterValue coordinateAddress(va_t Address, MemoryCoordinate Coordinate) {
  return {Coordinate == MemoryCoordinate::FrameRelative
              ? RegisterValue::Kind::StackAddress
              : RegisterValue::Kind::Constant,
          Address, 0};
}

std::tuple<uint64_t, uint64_t, unsigned>
memoryKey(const RegisterValue &Address, unsigned ByteWidth = sizeof(uint64_t)) {
  if (Address.ValueKind == RegisterValue::Kind::SymbolicAddress)
    return {Address.Value + 2, static_cast<uint64_t>(Address.Offset),
            ByteWidth};
  return {Address.ValueKind == RegisterValue::Kind::StackAddress ? 1 : 0,
          Address.Value, ByteWidth};
}

RegisterValue cellAddress(const std::tuple<uint64_t, uint64_t, unsigned> &Key) {
  const auto [Coordinate, Number, Width] = Key;
  if (Coordinate >= 2)
    return {RegisterValue::Kind::SymbolicAddress, Coordinate - 2,
            std::bit_cast<int64_t>(Number)};
  return {Coordinate == 1 ? RegisterValue::Kind::StackAddress
                          : RegisterValue::Kind::Constant,
          Number, 0};
}
} // namespace

std::optional<uint64_t> StoredRegisterMemory::frameTranslationBound() const {
  return Coordinates ? Coordinates->FrameTranslationLimit : std::nullopt;
}

const std::shared_ptr<const SymbolicAddressSpace> &
StoredRegisterMemory::symbolicAddresses() const {
  static const std::shared_ptr<const SymbolicAddressSpace> Empty;
  return Coordinates ? Coordinates->Addresses : Empty;
}

std::optional<UnsignedValueRange>
StoredRegisterMemory::valueRange(const RegisterValue &Value,
                                 bool AllowWrap) const {
  if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress)
    return unsignedValueRange(Value);
  const auto It = CapturedFacts.find(Value.Value);
  if (It == CapturedFacts.end() || !It->second.Range)
    return AllowWrap ? addressValueRange(Value, symbolicAddresses().get())
                     : unsignedValueRange(Value, symbolicAddresses().get());
  const auto Delta = static_cast<uint64_t>(Value.Offset);
  const auto &Range = *It->second.Range;
  if (AllowWrap || (Value.Offset >= 0 && Delta <= UINT64_MAX - Range.Upper) ||
      (Value.Offset < 0 && uint64_t{0} - Delta <= Range.Lower))
    return UnsignedValueRange{Range.Lower + Delta, Range.Upper + Delta};
  return std::nullopt;
}

void StoredRegisterMemory::refineCapturedRange(const RegisterValue &Value,
                                               UnsignedValueRange Range) {
  if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress)
    return;
  const auto Before = valueRange(Value);
  if (!Before || Range.Lower > Range.Upper || Range.Lower < Before->Lower ||
      Range.Upper > Before->Upper || Range == *Before)
    return;
  const auto Delta = static_cast<uint64_t>(Value.Offset);
  CapturedFacts[Value.Value].Range = {Range.Lower - Delta, Range.Upper - Delta};
}

namespace {
llvm::ConstantRange modularRange(UnsignedValueRange Range) {
  return llvm::ConstantRange::getNonEmpty(llvm::APInt(64, Range.Lower),
                                          llvm::APInt(64, Range.Upper + 1));
}

UnsignedValueRange inclusiveRange(const llvm::ConstantRange &Range) {
  return {Range.getLower().getZExtValue(),
          (Range.getUpper() - 1).getZExtValue()};
}
} // namespace

void StoredRegisterMemory::refineCapturedDifference(
    const RegisterValue &Value, const RegisterValue &Base,
    UnsignedValueRange Difference) {
  if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress ||
      Base.ValueKind != RegisterValue::Kind::SymbolicAddress ||
      Value.Value == Base.Value)
    return;
  uint64_t Child = Value.Value, Parent = Base.Value;
  auto Offset = modularRange(Difference)
                    .add(llvm::ConstantRange(llvm::APInt(
                        64, static_cast<uint64_t>(Base.Offset) -
                                static_cast<uint64_t>(Value.Offset))));
  if (Child < Parent) {
    std::swap(Child, Parent);
    Offset = llvm::ConstantRange(llvm::APInt(64, 0)).sub(Offset);
  }
  if (Offset.isFullSet())
    return;
  const auto Found = CapturedFacts.find(Child);
  if (Found != CapturedFacts.end() && Found->second.Difference) {
    if (Found->second.Difference->Base != Parent)
      return;
    Offset =
        Offset.intersectWith(modularRange(Found->second.Difference->Offset));
    if (Offset.isEmptySet())
      return;
  }
  CapturedFacts[Child].Difference = {Parent, inclusiveRange(Offset)};
}

std::optional<UnsignedValueRange>
StoredRegisterMemory::capturedDifference(const RegisterValue &Left,
                                         const RegisterValue &Right) const {
  if (Left.ValueKind != RegisterValue::Kind::SymbolicAddress ||
      Right.ValueKind != RegisterValue::Kind::SymbolicAddress)
    return std::nullopt;
  uint64_t L = Left.Value, R = Right.Value;
  auto Difference = llvm::ConstantRange(
      llvm::APInt(64, static_cast<uint64_t>(Left.Offset) -
                          static_cast<uint64_t>(Right.Offset)));
  // Both chains strictly descend. Move the larger ID until they meet or one
  // loses its proven parent; no numeric ordering of VM pointers is inferred.
  while (L != R) {
    const auto It = CapturedFacts.find(std::max(L, R));
    if (It == CapturedFacts.end() || !It->second.Difference)
      return std::nullopt;
    const auto &Relation = *It->second.Difference;
    if (L > R) {
      Difference = Difference.add(modularRange(Relation.Offset));
      L = Relation.Base;
    } else {
      Difference = Difference.sub(modularRange(Relation.Offset));
      R = Relation.Base;
    }
    if (Difference.isFullSet())
      return std::nullopt;
  }
  return inclusiveRange(Difference);
}

void StoredRegisterMemory::refineCapturedRanges(
    const StoredRegisterMemory &Other,
    llvm::function_ref<RegisterValue(RegisterValue)> Bind) {
  for (const auto &[ID, Fact] : Other.CapturedFacts) {
    if (!Fact.Range)
      continue;
    const auto &Range = *Fact.Range;
    RegisterValue Value{RegisterValue::Kind::SymbolicAddress, ID, 0};
    if (Bind)
      Value = Bind(Value);
    const auto Before = valueRange(Value);
    if (!Before)
      continue;
    const UnsignedValueRange Common{std::max(Before->Lower, Range.Lower),
                                    std::min(Before->Upper, Range.Upper)};
    if (Common.Lower <= Common.Upper)
      refineCapturedRange(Value, Common);
  }
  for (const auto &[ID, Fact] : Other.CapturedFacts) {
    if (!Fact.Difference)
      continue;
    const auto &Relation = *Fact.Difference;
    RegisterValue Value{RegisterValue::Kind::SymbolicAddress, ID, 0};
    RegisterValue Base{RegisterValue::Kind::SymbolicAddress, Relation.Base, 0};
    if (Bind) {
      Value = Bind(Value);
      Base = Bind(Base);
    }
    refineCapturedDifference(Value, Base, Relation.Offset);
  }
}

void StoredRegisterMemory::joinCapturedRanges(
    const StoredRegisterMemory &Other) {
  for (auto It = CapturedFacts.begin(); It != CapturedFacts.end();) {
    const auto Found = Other.CapturedFacts.find(It->first);
    if (Found == Other.CapturedFacts.end()) {
      It = CapturedFacts.erase(It);
      continue;
    }
    auto &Fact = It->second;
    const auto &OtherFact = Found->second;
    if (Fact.Difference && OtherFact.Difference &&
        Fact.Difference->Base == OtherFact.Difference->Base) {
      const auto Joined =
          modularRange(Fact.Difference->Offset)
              .unionWith(modularRange(OtherFact.Difference->Offset));
      if (Joined.isFullSet())
        Fact.Difference.reset();
      else
        Fact.Difference->Offset = inclusiveRange(Joined);
    } else {
      Fact.Difference.reset();
    }
    if (Fact.Range && OtherFact.Range) {
      Fact.Range->Lower = std::min(Fact.Range->Lower, OtherFact.Range->Lower);
      Fact.Range->Upper = std::max(Fact.Range->Upper, OtherFact.Range->Upper);
    } else {
      Fact.Range.reset();
    }
    if (!Fact.Range && !Fact.Difference)
      It = CapturedFacts.erase(It);
    else
      ++It;
  }
}

void StoredRegisterMemory::setFrameTranslationLimit(
    std::optional<uint64_t> Limit) {
  if (Limit == frameTranslationBound())
    return;
  Coordinates = std::make_shared<StoredMemoryCoordinates>(
      StoredMemoryCoordinates{Limit, symbolicAddresses()});
}

void StoredRegisterMemory::setSymbolicAddresses(
    std::shared_ptr<const SymbolicAddressSpace> Space) {
  if (Space == symbolicAddresses())
    return;
  discardCapturedRanges();
  PreferredCells.reset();
  Coordinates = std::make_shared<StoredMemoryCoordinates>(
      StoredMemoryCoordinates{frameTranslationBound(), std::move(Space)});
}

bool StoredRegisterMemory::operator==(const StoredRegisterMemory &Other) const {
  return Values == Other.Values && CapturedFacts == Other.CapturedFacts &&
         (!PreferredCells ? !Other.PreferredCells
                          : Other.PreferredCells &&
                                *PreferredCells == *Other.PreferredCells) &&
         frameTranslationBound() == Other.frameTranslationBound() &&
         symbolicAddresses() == Other.symbolicAddresses();
}

namespace {
constexpr size_t kFixedPointScratchCells =
    kMaxModeledScratchBytes / sizeof(uint64_t);
// Only ScopedRouteScratchCells widens this; it is never narrower.
thread_local size_t RouteScratchCells = kFixedPointScratchCells;

// Compare with the fixed-point limit first so ordinary writes never read the
// thread-local value.
bool scratchTableFull(size_t Cells) {
  return Cells >= kFixedPointScratchCells && Cells >= RouteScratchCells;
}
} // namespace

ScopedRouteScratchCells::ScopedRouteScratchCells(size_t Cells)
    : Previous(RouteScratchCells) {
  RouteScratchCells = std::max(Cells, kFixedPointScratchCells);
}

ScopedRouteScratchCells::~ScopedRouteScratchCells() {
  RouteScratchCells = Previous;
}

bool StoredRegisterMemory::preferredCell(const RegisterValue &Address) const {
  return PreferredCells &&
         std::find(PreferredCells->begin(), PreferredCells->end(), Address) !=
             PreferredCells->end();
}

void StoredRegisterMemory::preferCells(
    llvm::ArrayRef<RegisterValue> Addresses) {
  if (Addresses.empty())
    return;
  std::vector<RegisterValue> Preferred;
  Preferred.reserve(32);
  const auto Include = [&](const RegisterValue &Address) {
    if (memoryAddress(Address) && std::find(Preferred.begin(), Preferred.end(),
                                            Address) == Preferred.end())
      Preferred.push_back(Address);
  };
  for (const auto &Address : Addresses)
    Include(Address);
  if (PreferredCells)
    for (const auto &Address : *PreferredCells)
      Include(Address);
  constexpr size_t MaxPreferredCells = 32;
  if (Preferred.size() > MaxPreferredCells)
    Preferred.resize(MaxPreferredCells);
  PreferredCells =
      std::make_shared<const std::vector<RegisterValue>>(std::move(Preferred));
}

void StoredRegisterMemory::mergePreferredCells(
    const StoredRegisterMemory &Other) {
  if (Other.PreferredCells)
    preferCells(*Other.PreferredCells);
}

void StoredRegisterMemory::discardNarrowCells() {
  std::erase_if(Values, [](const auto &Cell) {
    return std::get<2>(Cell.first) != sizeof(uint64_t);
  });
}

void StoredRegisterMemory::discardWordCells() {
  std::erase_if(Values, [](const auto &Cell) {
    return std::get<2>(Cell.first) == sizeof(uint64_t);
  });
}

void StoredRegisterMemory::write(va_t Address, const RegisterValue &Value,
                                 MemoryCoordinate Coordinate) {
  writeValues(Address, ProvenValueSet(Value), Coordinate);
}

void StoredRegisterMemory::writeValues(va_t Address, ProvenValueSet Value,
                                       MemoryCoordinate Coordinate) {
  writeValues(coordinateAddress(Address, Coordinate), std::move(Value));
}

void StoredRegisterMemory::writeValues(
    const RegisterValue &Address, ProvenValueSet Value, unsigned ByteWidth,
    llvm::function_ref<bool(const StoredRegisterMemory &, const RegisterValue &,
                            unsigned)>
        CertifiedDisjoint) {
  const auto Key = memoryAddress(Address);
  invalidate(Address, ByteWidth, CertifiedDisjoint);
  Value = truncateStoredValue(Value, ByteWidth);
  if (Key && !Value.unknown()) {
    // The finite fact budget should not let a dense earlier aggregate copy
    // prevent a later definite store from being recorded. Removing an older
    // cell only loses precision; the new store still invalidates aliases.
    const auto NewKey = memoryKey(*Key, ByteWidth);
    if (scratchTableFull(Values.size())) {
      // Keep a nearby field in the same modeled scratch window, such as a
      // byte tag beside a payload word. If the first cell is farther away,
      // discard it instead of an unrelated captured object's field. This
      // only drops facts; alias invalidation above remains unconditional.
      auto Victim = Values.begin();
      const auto Coordinate = std::get<0>(NewKey);
      if (std::get<0>(Victim->first) == Coordinate) {
        const auto Last = std::prev(Values.end());
        const auto Position = std::get<1>(NewKey);
        const auto FirstPosition = std::get<1>(Victim->first);
        const auto FirstDistance = Position > FirstPosition
                                       ? Position - FirstPosition
                                       : FirstPosition - Position;
        if (FirstDistance <= kMaxModeledScratchBytes) {
          if (std::get<0>(Last->first) != Coordinate)
            Victim = Last;
          else {
            const auto LastPosition = std::get<1>(Last->first);
            const auto LastDistance = Position > LastPosition
                                          ? Position - LastPosition
                                          : LastPosition - Position;
            if (LastDistance > FirstDistance)
              Victim = Last;
          }
        }
      }
      if (preferredCell(cellAddress(Victim->first)))
        Victim =
            std::find_if(Values.begin(), Values.end(), [&](const auto &Cell) {
              return !preferredCell(cellAddress(Cell.first));
            });
      if (Victim == Values.end())
        return;
      Values.erase(Victim);
    }
    Values.emplace(NewKey, std::move(Value));
  }
}

void StoredRegisterMemory::invalidate(va_t Address, uint64_t Size,
                                      MemoryCoordinate Coordinate) {
  if (Size > UINT64_MAX - Address) {
    clear();
    return;
  }
  invalidate(coordinateAddress(Address, Coordinate), Size);
}

namespace {
// Inclusive intervals on the 64-bit address ring. Wrapping the endpoint is
// fine; wrapping the span instead covers the entire ring and cannot prove
// separation. Both the store and the typed cell have nonzero width.
std::optional<UnsignedValueRange> byteFootprint(UnsignedValueRange Starts,
                                                uint64_t Bytes) {
  if (Starts.Upper - Starts.Lower > UINT64_MAX - (Bytes - 1))
    return std::nullopt;
  Starts.Upper += Bytes - 1;
  return Starts;
}

bool disjointFootprints(UnsignedValueRange A, UnsignedValueRange B) {
  // Two nonempty arcs overlap iff either arc contains the other's start.
  return B.Lower - A.Lower > A.Upper - A.Lower &&
         A.Lower - B.Lower > B.Upper - B.Lower;
}
} // namespace

void StoredRegisterMemory::invalidate(
    const RegisterValue &Address, uint64_t Size,
    llvm::function_ref<bool(const StoredRegisterMemory &, const RegisterValue &,
                            unsigned)>
        CertifiedDisjoint) {
  if (Size == 0)
    return;
  const auto Key = memoryAddress(Address);
  const auto Footprint = [&](const RegisterValue &Start, uint64_t Bytes) {
    if (Start.ValueKind == RegisterValue::Kind::StackAddress) {
      const auto Translation = frameTranslationBound();
      if (!Translation)
        return std::optional<UnsignedValueRange>{};
      return byteFootprint({Start.Value, Start.Value + *Translation}, Bytes);
    }
    const auto Range = valueRange(Start, true);
    return Range ? byteFootprint(*Range, Bytes) : std::nullopt;
  };
  const auto Written = Footprint(Key.value_or(Address), Size);
  for (auto It = Values.begin(); It != Values.end();) {
    const auto Other = cellAddress(It->first);
    if (CertifiedDisjoint &&
        CertifiedDisjoint(*this, Other, std::get<2>(It->first))) {
      ++It;
      continue;
    }
    const bool SameAnchor =
        Key && Key->ValueKind == Other.ValueKind &&
        (Other.ValueKind != RegisterValue::Kind::SymbolicAddress ||
         Key->Value == Other.Value);
    bool Disjoint = false;
    if (SameAnchor) {
      const uint64_t Start =
          Other.ValueKind == RegisterValue::Kind::SymbolicAddress
              ? static_cast<uint64_t>(Other.Offset)
              : Other.Value;
      const uint64_t Write =
          Key->ValueKind == RegisterValue::Kind::SymbolicAddress
              ? static_cast<uint64_t>(Key->Offset)
              : Key->Value;
      Disjoint =
          Start - Write >= Size && Write - Start >= std::get<2>(It->first);
    } else {
      const unsigned Width = std::get<2>(It->first);
      if (const auto Difference = capturedDifference(Other, Address)) {
        // Express both footprints relative to the first written byte.
        const auto Relative = byteFootprint(*Difference, Width);
        Disjoint = Relative && disjointFootprints(*Relative, {0, Size - 1});
      }
      if (!Disjoint && Written) {
        const auto Existing = Footprint(Other, Width);
        Disjoint = Existing && disjointFootprints(*Existing, *Written);
      }
    }
    if (Disjoint)
      ++It;
    else
      It = Values.erase(It);
  }
}

void StoredRegisterMemory::invalidateFrom(va_t Address,
                                          MemoryCoordinate Coordinate) {
  const va_t RegionEnd = (Address / kMemoryRegionSize + 1) * kMemoryRegionSize;
  invalidate(Address, RegionEnd - Address, Coordinate);
}

void StoredRegisterMemory::discardFrameCoordinates() {
  std::erase_if(Values, [](const auto &Cell) {
    return std::get<0>(Cell.first) == 1 ||
           std::any_of(Cell.second.values().begin(), Cell.second.values().end(),
                       [](const RegisterValue &Value) {
                         return Value.ValueKind ==
                                RegisterValue::Kind::StackAddress;
                       });
  });
}

bool StoredRegisterMemory::translateFrameCoordinates(int64_t Delta) {
  if (Delta == 0)
    return true;
  const auto TranslateKey =
      [Delta](uint64_t Address) -> std::optional<uint64_t> {
    const uint64_t Bits = std::bit_cast<uint64_t>(Delta);
    if (Delta >= 0) {
      if (Bits > UINT64_MAX - Address)
        return std::nullopt;
      if (sizeof(uint64_t) > UINT64_MAX - (Address + Bits))
        return std::nullopt;
      return Address + Bits;
    }
    const uint64_t Magnitude = uint64_t{0} - Bits;
    if (Address < Magnitude)
      return std::nullopt;
    return Address - Magnitude;
  };
  for (const auto &[Key, Stored] : Values) {
    if (std::get<0>(Key) == 1 && !TranslateKey(std::get<1>(Key)))
      return false;
    for (const auto &Value : Stored.values()) {
      int64_t Offset;
      if (Value.ValueKind == RegisterValue::Kind::StackAddress &&
          llvm::AddOverflow(Value.Offset, Delta, Offset))
        return false;
    }
  }
  decltype(Values) Translated;
  while (!Values.empty()) {
    auto Node = Values.extract(Values.begin());
    if (std::get<0>(Node.key()) == 1)
      std::get<1>(Node.key()) = *TranslateKey(std::get<1>(Node.key()));
    std::optional<ProvenValueSet> Stored;
    for (auto Value : Node.mapped().values()) {
      if (Value.ValueKind == RegisterValue::Kind::StackAddress)
        Value.Offset += Delta;
      if (!Stored)
        Stored = Value;
      else
        Stored->join(Value);
    }
    Node.mapped() = std::move(*Stored);
    Translated.insert(std::move(Node));
  }
  Values = std::move(Translated);
  return true;
}

bool StoredRegisterMemory::canModelRange(const RegisterValue &Address,
                                         uint64_t Size) const {
  if (Size == 0 || Size > kMemoryRegionSize)
    return false;
  const auto Key = memoryAddress(Address);
  if (!Key)
    return false;
  if (Key->ValueKind == RegisterValue::Kind::SymbolicAddress)
    return true;
  if (Key->ValueKind != RegisterValue::Kind::StackAddress)
    return isScratchRange(Key->Value, Size);
  if (Size > UINT64_MAX - Key->Value)
    return false;
  const auto Translation = frameTranslationBound();
  if (!Translation)
    return true;
  const auto Starts = llvm::ConstantRange::getNonEmpty(
      llvm::APInt(64, Key->Value),
      llvm::APInt(64, Key->Value + *Translation + 1));
  for (const auto Region : {kStackStart, kHeapStart}) {
    const auto Valid = llvm::ConstantRange::getNonEmpty(
        llvm::APInt(64, Region),
        llvm::APInt(64, Region + kMemoryRegionSize - Size + 1));
    if (!Starts.intersectWith(Valid).isEmptySet())
      return true;
  }
  return false;
}

uint64_t StoredRegisterMemory::retainedByteEstimate() const {
  constexpr uint64_t NodeOverhead = 6 * sizeof(void *);
  uint64_t Allocated = 0;
  for (const auto &[Key, Value] : Values)
    Allocated += Value.allocatedBytes();
  return empty()
             ? 0
             : sizeof(*this) + Allocated +
                   (PreferredCells
                        ? sizeof(std::vector<RegisterValue>) +
                              PreferredCells->capacity() * sizeof(RegisterValue)
                        : 0) +
                   CapturedFacts.size() *
                       (sizeof(decltype(CapturedFacts)::value_type) +
                        NodeOverhead) +
                   Values.size() *
                       (sizeof(decltype(Values)::value_type) + NodeOverhead);
}

RegisterValue StoredRegisterMemory::read(va_t Address,
                                         MemoryCoordinate Coordinate) const {
  return readValues(Address, Coordinate).singleton();
}

const ProvenValueSet &
StoredRegisterMemory::readValues(va_t Address,
                                 MemoryCoordinate Coordinate) const {
  return readValues(coordinateAddress(Address, Coordinate));
}

const ProvenValueSet &
StoredRegisterMemory::readValues(const RegisterValue &Address,
                                 unsigned ByteWidth) const {
  const auto Key = memoryAddress(Address);
  static const ProvenValueSet Unknown;
  if (!Key)
    return Unknown;
  const auto It = Values.find(memoryKey(*Key, ByteWidth));
  if (It != Values.end())
    return It->second;
  if (Key->ValueKind == RegisterValue::Kind::SymbolicAddress) {
    const auto Bounds = valueRange(*Key, true);
    if (Bounds && Bounds->Lower == Bounds->Upper) {
      // Absolute cells hold unconditional facts. An exact captured alias can
      // read them, but the reverse would expose a conditional object's fields
      // on paths where that captured identity was never defined.
      const auto Absolute = Values.find(memoryKey(
          coordinateAddress(Bounds->Lower, MemoryCoordinate::Absolute),
          ByteWidth));
      if (Absolute != Values.end())
        return Absolute->second;
    }
  }
  if (Key->ValueKind == RegisterValue::Kind::SymbolicAddress &&
      !CapturedFacts.empty())
    for (const auto &[Cell, Stored] : Values) {
      if (std::get<2>(Cell) != ByteWidth)
        continue;
      const auto Difference = capturedDifference(*Key, cellAddress(Cell));
      if (Difference && Difference->Lower == 0 && Difference->Upper == 0)
        return Stored;
    }
  return Unknown;
}

ProvenValueSet StoredRegisterMemory::loadValues(const RegisterValue &Address,
                                                unsigned ByteWidth) const {
  const auto &Exact = readValues(Address, ByteWidth);
  if (!Exact.unknown() || Values.empty() ||
      (ByteWidth != 1 && ByteWidth != 2 && ByteWidth != 4))
    return Exact;

  const auto Key = memoryAddress(Address);
  if (!Key)
    return {};
  const auto [Coordinate, Position, MaxWidth] =
      memoryKey(*Key, sizeof(uint64_t));
  auto After = Values.upper_bound({Coordinate, Position, MaxWidth});
  // Captured displacements use modular coordinates. A store starting at a
  // negative displacement can contain a load at displacement zero.
  if (Position < sizeof(uint64_t) &&
      Key->ValueKind == RegisterValue::Kind::SymbolicAddress &&
      (After == Values.begin() ||
       std::get<0>(std::prev(After)->first) != Coordinate))
    After = Values.upper_bound({Coordinate, UINT64_MAX, MaxWidth});
  if (After == Values.begin())
    return {};
  const auto &[Cell, Stored] = *std::prev(After);
  const auto [Anchor, Start, Width] = Cell;
  const uint64_t Offset = Position - Start;
  if (Anchor != Coordinate || Width <= ByteWidth || Offset > Width - ByteWidth)
    return {};

  const uint64_t Mask = (uint64_t{1} << (ByteWidth * kBitsPerByte)) - 1;
  ProvenValueSet Result;
  for (const auto &Value : Stored.values()) {
    if (Value.ValueKind != RegisterValue::Kind::Constant || Value.Offset != 0)
      return {};
    const RegisterValue Bits{RegisterValue::Kind::Constant,
                             (Value.Value >> (Offset * kBitsPerByte)) & Mask,
                             0};
    if (Result.unknown())
      Result = Bits;
    else
      Result.join(Bits);
  }
  return Result;
}

void StoredRegisterMemory::meet(const StoredRegisterMemory &Other) {
  mergePreferredCells(Other);
  joinCapturedRanges(Other);
  const auto Bound = frameTranslationBound();
  const auto OtherBound = Other.frameTranslationBound();
  setFrameTranslationLimit(Bound && OtherBound
                               ? std::optional(std::max(*Bound, *OtherBound))
                               : std::nullopt);
  std::erase_if(Values, [&](const auto &Cell) {
    return Cell.second !=
           Other.readValues(cellAddress(Cell.first), std::get<2>(Cell.first));
  });
}

void StoredRegisterMemory::joinValues(const StoredRegisterMemory &Other) {
  mergePreferredCells(Other);
  joinCapturedRanges(Other);
  const auto Bound = frameTranslationBound();
  const auto OtherBound = Other.frameTranslationBound();
  setFrameTranslationLimit(Bound && OtherBound
                               ? std::optional(std::max(*Bound, *OtherBound))
                               : std::nullopt);
  for (auto It = Values.begin(); It != Values.end();) {
    It->second.join(
        Other.readValues(cellAddress(It->first), std::get<2>(It->first)),
        symbolicAddresses().get());
    if (It->second.unknown())
      It = Values.erase(It);
    else
      ++It;
  }
}

void MemoryModel::profile(llvm::FoldingSetNodeID &ID) const {
  ID.AddInteger(Runs.size());
  for (const auto &[Address, Bytes] : Runs) {
    ID.AddInteger(Address);
    ID.AddString(llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                                 Bytes.size()));
  }
}

void StoredRegisterMemory::profile(llvm::FoldingSetNodeID &ID) const {
  ID.AddInteger(PreferredCells ? PreferredCells->size() : 0);
  if (PreferredCells)
    for (const auto &Address : *PreferredCells) {
      ID.AddInteger(static_cast<unsigned>(Address.ValueKind));
      ID.AddInteger(Address.Value);
      ID.AddInteger(static_cast<uint64_t>(Address.Offset));
    }
  const auto Bound = frameTranslationBound();
  ID.AddBoolean(Bound.has_value());
  if (Bound)
    ID.AddInteger(*Bound);
  ID.AddInteger(CapturedFacts.size());
  for (const auto &[Capture, Fact] : CapturedFacts) {
    ID.AddInteger(Capture);
    ID.AddBoolean(Fact.Range.has_value());
    if (Fact.Range) {
      ID.AddInteger(Fact.Range->Lower);
      ID.AddInteger(Fact.Range->Upper);
    }
    ID.AddBoolean(Fact.Difference.has_value());
    if (Fact.Difference) {
      ID.AddInteger(Fact.Difference->Base);
      ID.AddInteger(Fact.Difference->Offset.Lower);
      ID.AddInteger(Fact.Difference->Offset.Upper);
    }
  }
  ID.AddInteger(Values.size());
  for (const auto &[Key, Value] : Values) {
    ID.AddInteger(std::get<0>(Key));
    ID.AddInteger(std::get<1>(Key));
    ID.AddInteger(std::get<2>(Key));
    Value.profile(ID);
  }
}

void StoredRegisterMemory::copyFrom(const StoredRegisterMemory &Source,
                                    va_t SourceAddress, va_t Destination,
                                    uint64_t Size,
                                    MemoryCoordinate SourceCoordinate,
                                    MemoryCoordinate DestinationCoordinate) {
  copyFrom(Source, coordinateAddress(SourceAddress, SourceCoordinate),
           coordinateAddress(Destination, DestinationCoordinate), Size);
}

void StoredRegisterMemory::copyFrom(
    const StoredRegisterMemory &Source, const RegisterValue &SourceAddress,
    const RegisterValue &Destination, uint64_t Size,
    llvm::function_ref<bool(const StoredRegisterMemory &, const RegisterValue &,
                            unsigned)>
        CertifiedDisjoint) {
  const auto From = memoryAddress(SourceAddress);
  const auto To = memoryAddress(Destination);
  std::vector<std::tuple<RegisterValue, unsigned, ProvenValueSet>> Copied;
  if (From && To)
    for (const auto &[Key, Value] : Source.Values) {
      const auto Cell = cellAddress(Key);
      if (Cell.ValueKind != From->ValueKind ||
          (Cell.ValueKind == RegisterValue::Kind::SymbolicAddress &&
           Cell.Value != From->Value))
        continue;
      const uint64_t Offset =
          Cell.ValueKind == RegisterValue::Kind::SymbolicAddress
              ? static_cast<uint64_t>(Cell.Offset) -
                    static_cast<uint64_t>(From->Offset)
              : Cell.Value - From->Value;
      if (Offset >= Size || std::get<2>(Key) > Size - Offset ||
          Offset > static_cast<uint64_t>(INT64_MAX))
        continue;
      if (auto Address = memoryAddress(*To, static_cast<int64_t>(Offset)))
        Copied.emplace_back(*Address, std::get<2>(Key), Value);
    }
  invalidate(Destination, Size, CertifiedDisjoint);
  // Invalidate the complete destination once. Repeated strong stores through
  // possibly aliasing anchors must not erase other snapshotted copy fields.
  // A full fact table must still admit the copied destination. Prefer
  // replacing old stack cells; copied words are a complete snapshot taken
  // before the destination was invalidated, and forgetting old facts is safe.
  const size_t Capacity = RouteScratchCells;
  const size_t KeepExisting =
      Copied.size() < Capacity ? Capacity - Copied.size() : 0;
  while (Values.size() > KeepExisting) {
    auto Victim =
        std::find_if(Values.rbegin(), Values.rend(), [&](const auto &Cell) {
          return std::get<0>(Cell.first) == 1 &&
                 !preferredCell(cellAddress(Cell.first));
        });
    if (Victim == Values.rend())
      Victim =
          std::find_if(Values.rbegin(), Values.rend(), [&](const auto &Cell) {
            return !preferredCell(cellAddress(Cell.first));
          });
    if (Victim == Values.rend())
      break;
    Values.erase(std::prev(Victim.base()));
  }
  for (const auto &[Address, Width, Value] : Copied) {
    if (Values.size() >= Capacity &&
        !Values.contains(memoryKey(Address, Width)))
      continue;
    Values[memoryKey(Address, Width)] = Value;
  }
}

void StoredRegisterMemory::transformSymbols(
    llvm::function_ref<RegisterValue(RegisterValue)> Map) {
  // A mapping can widen a name or change its displacement. Keep local bounds
  // only for identities it leaves unchanged. Map may need the source bounds
  // while converting the other identities to numeric values.
  if (PreferredCells) {
    const auto Preferred = *PreferredCells;
    PreferredCells.reset();
    llvm::SmallVector<RegisterValue, 16> TransformedPreferred;
    for (auto Address : Preferred) {
      if (Address.ValueKind == RegisterValue::Kind::SymbolicAddress)
        Address = Map(Address);
      if (memoryAddress(Address))
        TransformedPreferred.push_back(Address);
    }
    preferCells(TransformedPreferred);
  }
  decltype(Values) Transformed;
  for (const auto &[Key, Value] : Values) {
    auto Address = cellAddress(Key);
    if (Address.ValueKind == RegisterValue::Kind::SymbolicAddress)
      Address = Map(Address);
    const auto NewKey = memoryAddress(Address);
    if (!NewKey)
      continue;
    std::optional<ProvenValueSet> Stored;
    for (auto Alternative : Value.values()) {
      if (Alternative.ValueKind == RegisterValue::Kind::SymbolicAddress)
        Alternative = Map(Alternative);
      if (!Stored)
        Stored = Alternative;
      else
        Stored->join(Alternative);
    }
    if (Stored && !Stored->unknown())
      Transformed.emplace(memoryKey(*NewKey, std::get<2>(Key)),
                          std::move(*Stored));
  }
  Values = std::move(Transformed);
  decltype(CapturedFacts) RetainedFacts;
  for (const auto &[ID, Fact] : CapturedFacts) {
    const RegisterValue Capture{RegisterValue::Kind::SymbolicAddress, ID, 0};
    if (Map(Capture) != Capture)
      continue;
    auto Retained = Fact;
    if (Retained.Difference) {
      const RegisterValue Base{RegisterValue::Kind::SymbolicAddress,
                               Retained.Difference->Base, 0};
      if (Map(Base) != Base)
        Retained.Difference.reset();
    }
    if (Retained.Range || Retained.Difference)
      RetainedFacts.emplace(ID, std::move(Retained));
  }
  CapturedFacts = std::move(RetainedFacts);
}

void StoredRegisterMemory::renameCapture(uint64_t From, uint64_t To) {
  if (From == To)
    return;
  auto Facts = std::move(CapturedFacts);
  transformSymbols([&](RegisterValue Value) {
    if (Value.Value == From)
      Value.Value = To;
    return Value;
  });
  for (const auto &[ID, Fact] : Facts) {
    const uint64_t Renamed = ID == From ? To : ID;
    if (Fact.Range)
      CapturedFacts[Renamed].Range = Fact.Range;
    if (Fact.Difference) {
      const auto &Relation = *Fact.Difference;
      refineCapturedDifference(
          {RegisterValue::Kind::SymbolicAddress, Renamed, 0},
          {RegisterValue::Kind::SymbolicAddress,
           Relation.Base == From ? To : Relation.Base, 0},
          Relation.Offset);
    }
  }
}

void StoredRegisterMemory::visitCells(
    llvm::function_ref<void(const RegisterValue &, const ProvenValueSet &)>
        Visit) const {
  for (const auto &[Key, Value] : Values)
    if (std::get<2>(Key) == sizeof(uint64_t))
      Visit(cellAddress(Key), Value);
}

void StoredRegisterMemory::visitScalarCells(
    llvm::function_ref<void(const RegisterValue &, unsigned,
                            const ProvenValueSet &)>
        Visit) const {
  for (const auto &[Key, Value] : Values)
    Visit(cellAddress(Key), std::get<2>(Key), Value);
}

size_t StoredRegisterMemory::wordCount() const {
  return std::count_if(Values.begin(), Values.end(), [](const auto &Cell) {
    return std::get<2>(Cell.first) == sizeof(uint64_t);
  });
}

void StoredRegisterMemory::includeCells(
    const StoredRegisterMemory &Other,
    llvm::function_ref<bool(const RegisterValue &)> Include,
    bool PreferIncluded) {
  Other.visitScalarCells([&](const RegisterValue &Address, unsigned Width,
                             const ProvenValueSet &Value) {
    if (!Include(Address))
      return;
    const auto Key = memoryKey(Address, Width);
    if (PreferIncluded && Values.contains(Key))
      return;
    if (scratchTableFull(Values.size())) {
      if (!PreferIncluded)
        return;
      // A complete may-write proof can recover a caller-owned field that a
      // nested replay dropped solely because its finite cell table filled.
      // An exact symbolic pointer first replaces a narrow cell so several
      // proved caller pointers can coexist. A widened heap range cannot
      // claim that priority or multiply downstream replay paths.
      auto Victim = Values.end();
      if (Width == sizeof(uint64_t) &&
          Value.singleton().ValueKind == RegisterValue::Kind::SymbolicAddress)
        Victim =
            std::find_if(Values.begin(), Values.end(), [](const auto &Cell) {
              return std::get<2>(Cell.first) < sizeof(uint64_t);
            });
      if (Victim == Values.end()) {
        Victim = Values.lower_bound({1, 0, 0});
        if (Victim == Values.end() || std::get<0>(Victim->first) != 1)
          return;
      }
      Values.erase(Victim);
    }
    Values[Key] = Value;
  });
}

uint64_t ScratchState::retainedByteEstimate() const {
  return sizeof(*this) +
         (Memory.empty() ? 0 : Memory.retainedByteEstimate() - sizeof(Memory)) +
         (Values.empty() ? 0 : Values.retainedByteEstimate() - sizeof(Values));
}

void ScratchState::clear() {
  Memory.clear();
  Values.clear();
}

void ScratchState::invalidate(va_t Address, uint64_t Size) {
  Memory.invalidate(Address, Size);
  Values.invalidate(Address, Size);
}

void ScratchState::invalidateFrom(va_t Address) {
  Memory.invalidateFrom(Address);
  Values.invalidateFrom(Address);
}

void ScratchState::meet(const ScratchState &Other) {
  Memory.meet(Other.Memory);
  Values.meet(Other.Values);
}

bool ScratchState::operator==(const ScratchState &Other) const {
  return Memory == Other.Memory && Values == Other.Values;
}

} // namespace neverd::sbf

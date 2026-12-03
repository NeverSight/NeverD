//===- SBFCallXContextFlow.cpp - Interprocedural CALLX must-facts ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Solves whole-function CFGs with input-keyed argument, return and scratch
/// summaries. Only the final summary dependency graph supplies CALLX evidence.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXMemoryEffects.h"
#include "SBFCompletedAccountArray.h"
#include "SBFReturnedWordTargets.h"

#include "neverd/sbf/analysis/SBFAnalysisLimits.h"
#include "neverd/sbf/analysis/SBFCallXContexts.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"
#include "neverd/sbf/runtime/SBFVMConfig.h"
#include "neverd/sbf/solana/SBFAccountLayout.h"
#include "neverd/support/WideInteger.h"

#include "llvm/ADT/FoldingSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::sbf {
namespace {

using namespace callx_detail;

using MissingRegisters = std::array<CallXMissingFact, kRegisterCount>;

constexpr uint16_t AllRegisters = (uint16_t{1} << kRegisterCount) - 1;
constexpr uint8_t AllRecordBooleanFields = 0x7;
constexpr uint64_t CheckedHeapBytes = 32768;
constexpr uint64_t CheckedHeapTop = kHeapStart + CheckedHeapBytes;

// The array consumes 48*n bytes and each of at most n original records
// consumes two boxes (32+40). Duplicates reuse earlier boxes.
constexpr uint64_t CheckedBoxFloor =
    CheckedHeapTop - (48 + 32 + 40) * kMaxInstructionAccountCount;
static_assert(CheckedBoxFloor >= kHeapStart + sizeof(uint64_t));

bool isCheckedBoundedHeapRange(RegisterValue Pointer) {
  if (Pointer.ValueKind != RegisterValue::Kind::UnsignedRange)
    return false;
  const auto Range = unsignedValueRange(Pointer);
  return Range && Range->Lower >= kHeapStart + sizeof(uint64_t) &&
         Range->Lower <= Range->Upper &&
         Range->Upper <= CheckedHeapTop - kBoundedAllocationBytes;
}

bool mayWriteCheckedBoxFields(const ProvenValueSet &Bases, int64_t Offset,
                              uint64_t Size,
                              const StoredRegisterMemory &Facts) {
  return mayWriteWindow(Bases, Offset, Size, Facts, CheckedBoxFloor + 16,
                        CheckedHeapTop);
}

// Recognize the complete guest bump allocator before using a relational heap
// fact. Its success path subtracts the request, aligns down to eight, rejects
// addresses below the first heap word, stores the result there, and returns
// that same result. Matching every raw instruction also covers the failure
// branches and prevents an unrelated callee summary from claiming this rule.
bool isCheckedHeapBumpAllocator(const SBFProgram &Program, size_t Wrapper) {
  const auto &Text = Program.Low.Instructions;
  if (Wrapper >= Text.size() || Text.size() - Wrapper < 2)
    return false;
  const auto &Call = Text[Wrapper];
  const auto &Exit = Text[Wrapper + 1];
  if (Call.Slot != Wrapper || Call.RawOpcode != 0x85 || Call.Dst != 0 ||
      Call.Src != 1 || Call.Offset != 0 || !Call.CallTarget ||
      (dispatchesRuntimeSyscall(Call.Call, Call.Dispatch) &&
       Program.isSyscallRegistered(static_cast<uint32_t>(Call.Immediate))) ||
      Exit.Slot != Wrapper + 1 || Exit.RawOpcode != 0x95 || Exit.Dst != 0 ||
      Exit.Src != 0 || Exit.Offset != 0 || Exit.RawImmediate != 0)
    return false;
  const size_t Core = *Call.CallTarget;
  struct RawInstruction {
    uint8_t Opcode, Dst, Src;
    int16_t Offset;
    int32_t Immediate;
  };
  static constexpr std::array<RawInstruction, 26> Shape{{
      {0x18, 3, 0, 0, 0},
      {0, 0, 0, 0, 3},
      {0x79, 3, 3, 0, 0},
      {0x18, 4, 0, 0, static_cast<int32_t>(CheckedHeapBytes)},
      {0, 0, 0, 0, 3},
      {0x15, 3, 0, 1, 0},
      {0xbf, 4, 3, 0, 0},
      {0xbf, 3, 4, 0, 0},
      {0x1f, 3, 1, 0, 0},
      {0xb7, 0, 0, 0, 0},
      {0xb7, 5, 0, 0, 1},
      {0x2d, 3, 4, 1, 0},
      {0xb7, 5, 0, 0, 0},
      {0xb7, 1, 0, 0, 0},
      {0x55, 5, 0, 1, 0},
      {0xbf, 1, 3, 0, 0},
      {0x87, 2, 0, 0, 0},
      {0x5f, 1, 2, 0, 0},
      {0x18, 2, 0, 0, 8},
      {0, 0, 0, 0, 3},
      {0x2d, 2, 1, 4, 0},
      {0x18, 2, 0, 0, 0},
      {0, 0, 0, 0, 3},
      {0x7b, 2, 1, 0, 0},
      {0xbf, 0, 1, 0, 0},
      {0x95, 0, 0, 0, 0},
  }};
  if (Core >= Text.size() || Text.size() - Core < Shape.size())
    return false;
  for (size_t I = 0; I < Shape.size(); ++I) {
    const auto &Actual = Text[Core + I];
    const auto &Expected = Shape[I];
    // The decoded continuation of LDDW intentionally clears its operand
    // fields, so compare the preserved bytes for every slot in the shape.
    const auto &Bytes = Actual.Encoding;
    const uint16_t Offset = uint16_t(Bytes[2]) | uint16_t(Bytes[3]) << 8;
    const uint32_t Immediate = uint32_t(Bytes[4]) | uint32_t(Bytes[5]) << 8 |
                               uint32_t(Bytes[6]) << 16 |
                               uint32_t(Bytes[7]) << 24;
    if (Actual.Slot != Core + I || Bytes[0] != Expected.Opcode ||
        (Bytes[1] & 15) != Expected.Dst || Bytes[1] >> 4 != Expected.Src ||
        Offset != static_cast<uint16_t>(Expected.Offset) ||
        Immediate != static_cast<uint32_t>(Expected.Immediate))
      return false;
  }
  return true;
}

// This guest copy helper writes exactly [r1,r1+r3) on every returning path.
// For r3 < 128 it copies floor(r3/8) words and the remaining bytes; the
// other arm calls the registered memcpy syscall with the original arguments.
// Match its complete raw body so no unexamined store or call inherits that
// footprint. The caller must separately prove the destination and length.
bool isBoundedGuestMemcpy(const SBFProgram &Program, size_t Entry) {
  const auto &Text = Program.Low.Instructions;
  struct RawInstruction {
    uint8_t Opcode, Dst, Src;
    int16_t Offset;
    int32_t Immediate;
  };
  static constexpr std::array<RawInstruction, 35> Shape{{
      {0xbf, 6, 1, 0, 0},   {0xbf, 4, 3, 0, 0},  {0x77, 4, 0, 0, 3},
      {0xbf, 1, 4, 0, 0},   {0x27, 1, 0, 0, -7}, {0x0f, 1, 3, 0, 0},
      {0x25, 1, 0, 24, 15}, {0xb7, 1, 0, 0, 0},  {0xb7, 5, 0, 0, 8},
      {0x2d, 5, 3, 11, 0},  {0xb7, 1, 0, 0, 0},  {0xb7, 5, 0, 0, 0},
      {0xbf, 0, 6, 0, 0},   {0x0f, 0, 1, 0, 0},  {0xbf, 7, 2, 0, 0},
      {0x0f, 7, 1, 0, 0},   {0x79, 7, 7, 0, 0},  {0x7b, 0, 7, 0, 0},
      {0x07, 1, 0, 0, 8},   {0x07, 5, 0, 0, 1},  {0x2d, 4, 5, -9, 0},
      {0x7d, 1, 3, 11, 0},  {0xbf, 4, 6, 0, 0},  {0x0f, 4, 1, 0, 0},
      {0xbf, 5, 2, 0, 0},   {0x0f, 5, 1, 0, 0},  {0x71, 5, 5, 0, 0},
      {0x73, 4, 5, 0, 0},   {0x07, 1, 0, 0, 1},  {0x6d, 3, 1, -8, 0},
      {0x05, 0, 0, 2, 0},   {0xbf, 1, 6, 0, 0},  {0x85, 0, 1, 0, -1},
      {0xbf, 0, 6, 0, 0},   {0x95, 0, 0, 0, 0},
  }};
  if (Entry >= Text.size() || Text.size() - Entry < Shape.size())
    return false;
  for (size_t I = 0; I < Shape.size(); ++I) {
    const auto &Actual = Text[Entry + I];
    const auto &Expected = Shape[I];
    const auto &Bytes = Actual.Encoding;
    const uint16_t Offset = uint16_t(Bytes[2]) | uint16_t(Bytes[3]) << 8;
    const uint32_t Immediate = uint32_t(Bytes[4]) | uint32_t(Bytes[5]) << 8 |
                               uint32_t(Bytes[6]) << 16 |
                               uint32_t(Bytes[7]) << 24;
    if (Actual.Slot != Entry + I || Bytes[0] != Expected.Opcode ||
        (Bytes[1] & 15) != Expected.Dst || Bytes[1] >> 4 != Expected.Src ||
        Offset != static_cast<uint16_t>(Expected.Offset) ||
        (I != 32 && Immediate != static_cast<uint32_t>(Expected.Immediate)))
      return false;
  }
  const auto &Transfer = Text[Entry + 32];
  return Transfer.Call == CallKind::Syscall && Transfer.Syscall &&
         Transfer.Syscall->ID == Syscall::Memcpy &&
         Program.isSyscallRegistered(Transfer.SyscallHash);
}

void relateBumpToEarlierCursor(StoredRegisterMemory &Memory,
                               const RegisterValue &Earlier,
                               const ProvenValueSet &Returned,
                               uint64_t MinimumRequest) {
  if (MinimumRequest == 0 || MinimumRequest >= CheckedHeapBytes)
    return;
  const auto EarlierRange = Memory.valueRange(Earlier);
  if (Earlier.ValueKind != RegisterValue::Kind::SymbolicAddress ||
      !EarlierRange || EarlierRange->Lower < kHeapStart + sizeof(uint64_t) ||
      EarlierRange->Upper > CheckedHeapTop || Returned.unknown())
    return;
  for (const auto &Value : Returned.values()) {
    const auto Range = Memory.valueRange(Value);
    if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress ||
        Value.Value == Earlier.Value || !Range || Range->Lower == 0 ||
        Range->Upper < kHeapStart + sizeof(uint64_t) ||
        Range->Lower > CheckedHeapTop - MinimumRequest)
      continue;
    // The authenticated bump returns B=align_down(H-N) on success. Since
    // H<=Earlier and N>=MinimumRequest, B-Earlier is in
    // [-(heap_size-8), -MinimumRequest]. Its checked success guard also
    // bounds B within the heap, even if a scalar subtraction widened the
    // captured return's numeric upper bound through modular wraparound.
    Memory.refineCapturedRange(
        Value, {std::max(Range->Lower, kHeapStart + sizeof(uint64_t)),
                std::min(Range->Upper, CheckedHeapTop - MinimumRequest)});
    Memory.refineCapturedDifference(
        Value, Earlier,
        {uint64_t{0} - (CheckedHeapBytes - sizeof(uint64_t)),
         uint64_t{0} - MinimumRequest});
  }
}

void relateBumpToHeapFence(StoredRegisterMemory &Memory,
                           const CompletedArrayPrefix &Before,
                           const ProvenValueSet &Returned,
                           uint64_t MinimumRequest) {
  if (Before.HeapBelowArray && Before.HeapFence)
    relateBumpToEarlierCursor(Memory, *Before.HeapFence, Returned,
                              MinimumRequest);
}

struct CallInputs {
  uint16_t Registers = AllRegisters;
  bool Memory = true;
};

struct InstructionDependencies {
  uint16_t Reads = 0;
  uint16_t Writes = 0;
  bool Memory = false;
};

InstructionDependencies instructionDependencies(const MedInstruction &I,
                                                CallInputs Callee = {}) {
  InstructionDependencies Result;
  if (I.Semantics.WritesDestination)
    Result.Writes = registerBit(I.Dst);
  if (I.Call != CallKind::None) {
    Result.Writes |= (uint16_t{1} << callClobberedRegisterCount(I.Call)) - 1;
    if (I.Call == CallKind::Syscall) {
      // The host sees only its five argument carriers. Its memory is opaque.
      Result.Reads = ((uint16_t{1} << kArgumentRegisterCount) - 1)
                     << kFirstArgumentRegister;
      Result.Memory = true;
    } else {
      Result.Reads = Callee.Registers;
      Result.Memory = Callee.Memory;
    }
    if (I.Op == Operation::CallX)
      Result.Reads |= registerBit(I.CallRegister);
    return Result;
  }
  if (I.Op == Operation::Exit)
    Result.Reads |= registerBit(kReturnRegister);
  Result.Memory = I.Op == Operation::Load;
  switch (I.Form) {
  case OperandForm::Dst:
  case OperandForm::Endian:
  case OperandForm::BranchImm:
  case OperandForm::StoreImm:
    Result.Reads |= registerBit(I.Dst);
    break;
  case OperandForm::DstImm:
    if (I.Op != Operation::Mov)
      Result.Reads |= registerBit(I.Dst);
    break;
  case OperandForm::DstSrc:
    if (I.Op != Operation::Mov)
      Result.Reads |= registerBit(I.Dst);
    Result.Reads |= registerBit(I.Src);
    break;
  case OperandForm::Load:
    Result.Reads |= registerBit(I.Src);
    break;
  case OperandForm::StoreReg:
  case OperandForm::BranchReg:
    Result.Reads |= registerBit(I.Dst) | registerBit(I.Src);
    break;
  default:
    break;
  }
  return Result;
}

using ::neverd::sbf::pushAbstractFrame;

bool savedOuterFramePointerCell(const StoredRegisterMemory &Memory,
                                const RegisterValue &FrameTop,
                                uint64_t FrameStride,
                                const RegisterValue &Cell) {
  if (FrameTop.ValueKind != RegisterValue::Kind::StackAddress ||
      Cell.ValueKind != RegisterValue::Kind::StackAddress ||
      FrameTop.Value < FrameStride || Cell.Value >= FrameTop.Value ||
      FrameTop.Value - Cell.Value > FrameStride)
    return false;
  const auto Saved = Memory.readValues(Cell).singleton();
  if (Saved.ValueKind != RegisterValue::Kind::StackAddress)
    return false;
  const auto Pointer = memoryAddress(Saved);
  return Pointer && Pointer->ValueKind == RegisterValue::Kind::StackAddress &&
         Pointer->Value < FrameTop.Value - FrameStride;
}

struct CaptureDefinition {
  size_t Owner;
  size_t BlockOrder;
};

struct TaggedMemoryCase {
  ProvenValueSet Tags;
  StoredRegisterMemory Values;
  MemoryPostconditions Postconditions;
  // A tag may distinguish checked pointer cells from an error arm that leaves
  // the same output cell unwritten. Carry those markers only for the same
  // completed array as the caller's live prefix.
  std::optional<RegisterValue> BorrowArraySource;
  StoredRegisterMemory BorrowCells;
  // May-definition history, independent of whether an object's fields remain
  // known. Summary names are rebound only when they escape into the caller.
  std::vector<uint64_t> DefinedCaptures;

  bool operator==(const TaggedMemoryCase &) const = default;
};

void collectTaggedBorrowCells(
    TaggedMemoryCase &Case, const std::optional<CompletedArrayPrefix> &Prefix,
    const StoredRegisterMemory &Values, const RegisterValue &OutputBase,
    const std::shared_ptr<const StoredMemoryCoordinates> &Coordinates) {
  if (!Prefix)
    return;
  Case.BorrowArraySource = Prefix->ArraySource;
  Case.BorrowCells.setCoordinates(Coordinates);
  Case.BorrowCells.refineCapturedRanges(Prefix->Cells);
  // These markers held simultaneously in the completed prefix. Copying them
  // as individual strong stores would erase earlier captured cells whose
  // numeric ranges overlap even though the checked allocation order keeps
  // the actual cells disjoint. Box markers also need the selected tag: an
  // error arm may leave the same output word unwritten.
  Case.BorrowCells.includeCells(Prefix->Cells, [&](const RegisterValue &Cell) {
    const auto &Markers = Prefix->Cells.readValues(Cell);
    const auto Marker = Markers.singleton();
    return isRecordHeadPointerWitness(Marker) ||
           isRecordFieldPointerWitnessSet(Markers) ||
           (Marker.ValueKind == RegisterValue::Kind::Constant &&
            (Marker.Value == 7 || Marker.Value == 8 || Marker.Value == 9 ||
             Marker.Value == 10 || Marker.Value == 11));
  });
  if (const auto Output = memoryAddress(OutputBase);
      Output && Output->ValueKind == RegisterValue::Kind::StackAddress)
    Values.visitScalarCells([&](const RegisterValue &Cell, unsigned Width,
                                const ProvenValueSet &Stored) {
      const auto Marker = Prefix->Cells.readValues(Cell).singleton();
      if (Width != sizeof(uint64_t) ||
          Cell.ValueKind != RegisterValue::Kind::StackAddress ||
          Cell.Value < Output->Value ||
          Cell.Value - Output->Value > kMaxModeledScratchBytes - Width ||
          Marker.ValueKind != RegisterValue::Kind::Constant ||
          Marker.Value != 8 || Marker.Offset < 0)
        return;
      const auto Field = Prefix->recordObjectField(Stored);
      if (!Field ||
          !Prefix->writeInsideAllocation(Stored, 0, kBoundedAllocationBytes))
        return;
      // The tag selects this exact output pointer. Keep its field address
      // as a witness while the ordinary scalar value may widen at return.
      Case.BorrowCells.writeValues(Cell, *Field);
    });
  if (OutputBase.ValueKind == RegisterValue::Kind::StackAddress)
    if (const auto Payload = memoryAddress(OutputBase, sizeof(uint64_t));
        Payload &&
        Prefix->writeInsideAllocation(Values.readValues(*Payload), 0,
                                      kBoundedAllocationBytes) &&
        !isRecordHeadPointerWitness(
            Case.BorrowCells.readValues(*Payload).singleton()) &&
        !isRecordFieldPointerWitnessSet(
            Case.BorrowCells.readValues(*Payload)) &&
        Case.BorrowCells.readValues(*Payload).singleton().Value != 8)
      Case.BorrowCells.writeValues(
          *Payload, RegisterValue{RegisterValue::Kind::Constant, 8, 0});
}

void meetTaggedBorrowCells(TaggedMemoryCase &Left,
                           const TaggedMemoryCase &Right) {
  if (Left.BorrowArraySource != Right.BorrowArraySource) {
    Left.BorrowArraySource.reset();
    Left.BorrowCells.clear();
  } else {
    meetBoundedAllocationMarkers(Left.BorrowCells, Right.BorrowCells);
  }
}

// A complete, bounded collection of returned tag cases. The summary address is
// entry-relative; a caller substitutes it before retaining any conditional
// cells. Register copies refer to this tag only until their next definition.
struct TaggedMemory {
  RegisterValue Address;
  unsigned Width = 0;
  uint16_t Registers = 0;
  std::vector<TaggedMemoryCase> Cases;
  // Only names newly introduced by this call can be removed by selecting a
  // case. A definition that predates the call remains part of caller history.
  std::vector<uint64_t> ConditionalCaptures;

  uint64_t retainedByteEstimate() const {
    uint64_t Bytes = Cases.capacity() * sizeof(TaggedMemoryCase) +
                     ConditionalCaptures.capacity() * sizeof(uint64_t);
    for (const auto &Case : Cases)
      Bytes += Case.Tags.allocatedBytes() + Case.Values.retainedByteEstimate() +
               Case.Postconditions.retainedByteEstimate() +
               Case.BorrowCells.retainedByteEstimate() +
               Case.DefinedCaptures.capacity() * sizeof(uint64_t);
    return Bytes;
  }

  bool operator==(const TaggedMemory &) const = default;
};

struct NullableCapture {
  RegisterValue Value;
  uint16_t Registers;
  bool ConditionalDefinition = true;
  // Full-width stores of this exact value on every non-null path. Numeric
  // ranges and independent expression alternatives do not establish identity.
  StoredRegisterMemory Values;
  MemoryPostconditions Postconditions;
  // Numeric constraint valid only when this exact affine value is returned.
  std::optional<UnsignedValueRange> Bounds;

  uint64_t retainedByteEstimate() const {
    return Values.retainedByteEstimate() +
           Postconditions.retainedByteEstimate();
  }

  bool operator==(const NullableCapture &) const = default;
};

void joinDefinedObjectFields(StoredRegisterMemory &Values,
                             llvm::ArrayRef<uint64_t> Defined,
                             const StoredRegisterMemory &Other,
                             llvm::ArrayRef<uint64_t> OtherDefined) {
  StoredRegisterMemory ConditionalObjects;
  const auto Include = [&](const StoredRegisterMemory &Memory,
                           llvm::ArrayRef<uint64_t> Present,
                           llvm::ArrayRef<uint64_t> Absent) {
    if (Present.empty())
      return;
    ConditionalObjects.includeCells(Memory, [&](const auto &Address) {
      return Address.ValueKind == RegisterValue::Kind::SymbolicAddress &&
             std::binary_search(Present.begin(), Present.end(),
                                Address.Value) &&
             !std::binary_search(Absent.begin(), Absent.end(), Address.Value);
    });
  };
  Include(Values, Defined, OtherDefined);
  Include(Other, OtherDefined, Defined);
  Values.joinValues(Other);
  Values.includeCells(ConditionalObjects, [](const auto &) { return true; });
}

// One current comparison and its Boolean carriers. Operands name the current
// register contents, not equal-looking unknown values. Definitions invalidate
// the relation; joins retain only facts supplied by every incoming path.
struct ScalarPredicate {
  const MedInstruction *Comparison;
  std::optional<bool> Taken;
  uint16_t Positive = 0;
  uint16_t Negative = 0;
  uint16_t LeftAliases;
  uint16_t RightAliases;

  ScalarPredicate(const MedInstruction &Instruction, bool Outcome)
      : Comparison(&Instruction), Taken(Outcome),
        LeftAliases(registerBit(Instruction.Dst)),
        RightAliases(Instruction.Semantics.Source ==
                             OperandSourceKind::SourceRegister
                         ? registerBit(Instruction.Src)
                         : 0) {}

  bool sameCondition(const MedInstruction &Other) const {
    return Comparison->Op == Other.Op && Comparison->Width == Other.Width &&
           Comparison->Dst == Other.Dst &&
           Comparison->Semantics.Source == Other.Semantics.Source &&
           (Comparison->Semantics.Source == OperandSourceKind::SourceRegister
                ? Comparison->Src == Other.Src
                : normalizeImmediate(Comparison->Immediate,
                                     Comparison->Semantics.Immediate) ==
                      normalizeImmediate(Other.Immediate,
                                         Other.Semantics.Immediate));
  }

  uint16_t operands() const {
    return registerBit(Comparison->Dst) |
           (Comparison->Semantics.Source == OperandSourceKind::SourceRegister
                ? registerBit(Comparison->Src)
                : 0);
  }

  std::pair<uint16_t, uint16_t>
  carriers(const std::array<ProvenValueSet, kRegisterCount> &Registers) const {
    uint16_t True = Positive, False = Negative;
    if (Taken)
      for (unsigned R = 0; R < kRegisterCount; ++R) {
        const auto Value = Registers[R].singleton();
        if (Value.ValueKind != RegisterValue::Kind::Constant || Value.Value > 1)
          continue;
        (Value.Value == *Taken ? True : False) |= registerBit(R);
      }
    return {True, False};
  }

  bool operator==(const ScalarPredicate &Other) const {
    return sameCondition(*Other.Comparison) && Taken == Other.Taken &&
           Positive == Other.Positive && Negative == Other.Negative &&
           LeftAliases == Other.LeftAliases &&
           RightAliases == Other.RightAliases;
  }
};

// Path-local relation to the validated ABIv1 count n. Every current carrier
// equals some i<n; every next carrier equals i+1, and every earlier carrier
// is less than that i. The represented i may differ across CFG predecessors,
// so joining retains only carriers present on both.
// This is function-local: a callee never inherits the caller's index names.
struct CheckedCountIndex {
  uint16_t Current = 0;
  uint16_t Next = 0;
  uint16_t Earlier = 0;
  bool First = true;
  StoredRegisterMemory CurrentSpills;
  StoredRegisterMemory NextSpills;
  StoredRegisterMemory EarlierSpills;
  // A validated ABIv1 header for the same current index. The next-offset
  // stages follow the serializer's original and duplicate recurrences.
  uint16_t HeaderOffset = 0;
  uint16_t HeaderAddress = 0;
  uint16_t Marker = 0;
  uint16_t DataLength = 0;
  uint16_t DataAddress = 0;
  uint16_t OffsetPlusLength = 0;
  uint16_t OffsetBeforeAlign = 0;
  uint16_t OffsetAligned = 0;
  uint16_t BeforeNextEight = 0;
  uint16_t NextHeaderOffset = 0;
  bool Original = false;
  bool Duplicate = false;
  // Once the committed next index equals the checked account count, its
  // next-header cursor is the serialized instruction-data length word.
  bool Terminal = false;
  uint16_t TailOffset = 0;
  uint16_t TailAddress = 0;
  uint16_t TailLength = 0;
  uint16_t InstructionDataOffset = 0;
  uint16_t InstructionDataAddress = 0;
  uint16_t ProgramIDOffset = 0;
  uint16_t ProgramIDAddress = 0;
  // One fixed array base and a must-fact for both pointer fields in every
  // record before the current checked index. A newly committed record joins
  // the prefix only after both fields have been proved below this base.
  std::optional<RegisterValue> ArrayBase;
  uint16_t ArrayBaseRegisters = 0;
  StoredRegisterMemory ArrayBaseSpills;
  bool InitializedPrefix = false;
  // Every committed record's +0 word is a key pointer into a checked ABIv1
  // header. This fact is independent of the paired box and data fields.
  bool KeyPointerPrefix = false;
  bool PendingKeyPointer = false;
  uint16_t KeyPointer = 0;
  uint8_t PrefixBooleanFields = 0;
  uint8_t PendingBooleanFields = 0;
  uint8_t PrefixBoxFields = 0;
  uint8_t PendingBoxFields = 0;
  uint8_t FreshBoxFields = 0;
  // Every committed record also stores at +24 a pointer into the validated
  // input region. Originals derive it from their checked header; duplicates
  // copy it from a strictly earlier committed record.
  bool PendingInputPointer = false;
  uint16_t InputPointer = 0;
  StoredRegisterMemory InputPointerSpills;
  // At the current index, the heap word is aligned and lies in
  // [A-72*i,A]. Stage 32/72 records the first/second successful box
  // allocation before i is incremented; a duplicate stays at stage zero.
  // Ready is the common envelope after either branch committed both fields.
  bool HeapCursorEnvelope = false;
  uint8_t HeapCursorStage = 0;
  static constexpr uint8_t ReadyStage = 255;
  bool RecordCommittedForNext = false;
  std::optional<RegisterValue> FreshFirst;
  std::optional<RegisterValue> FreshSecond;
  // The allocation identity is existential across loop iterations. Keep
  // path-local carrier roles when distinct captures meet at an acyclic
  // branch; only the current iteration's boxes can carry these roles.
  uint16_t FreshFirstRegisters = 0;
  uint16_t FreshSecondRegisters = 0;
  StoredRegisterMemory FreshFirstSpills;
  bool FreshFirstCount : 1 = false;
  bool FreshSecondCount : 1 = false;
  bool PendingFirst : 1 = false;
  bool PendingSecond : 1 = false;
  uint16_t ScaledCurrent = 0;
  uint16_t ScaledEarlier = 0;
  uint16_t CurrentRecord = 0;
  uint16_t EarlierRecord = 0;
  std::array<uint16_t, kRegisterCount> EarlierRecordSources{};
  uint16_t FirstEarlierScale = 0;
  bool PairedEarlier : 1 = false;
  bool BorrowFirstUpdated : 1 = false;
  bool BorrowSecondUpdated : 1 = false;
  uint16_t FirstBox = 0;
  uint16_t SecondBox = 0;
  uint16_t FirstCount = 0;
  uint16_t SecondCount = 0;
  uint16_t FirstNextCount = 0;
  uint16_t SecondNextCount = 0;

  void clearPrefix() {
    ArrayBase.reset();
    ArrayBaseRegisters = 0;
    ArrayBaseSpills.clear();
    InitializedPrefix = PendingFirst = PendingSecond = false;
    KeyPointerPrefix = PendingKeyPointer = false;
    KeyPointer = 0;
    PrefixBooleanFields = PendingBooleanFields = 0;
    PrefixBoxFields = PendingBoxFields = FreshBoxFields = 0;
    PendingInputPointer = false;
    InputPointer = 0;
    InputPointerSpills.clear();
    HeapCursorEnvelope = false;
    HeapCursorStage = 0;
    RecordCommittedForNext = false;
    FreshFirst.reset();
    FreshSecond.reset();
    FreshFirstRegisters = FreshSecondRegisters = 0;
    FreshFirstSpills.clear();
    FreshFirstCount = FreshSecondCount = false;
    ScaledCurrent = ScaledEarlier = CurrentRecord = EarlierRecord = 0;
    FirstBox = SecondBox = 0;
    EarlierRecordSources.fill(0);
    FirstEarlierScale = 0;
    PairedEarlier = BorrowFirstUpdated = BorrowSecondUpdated = false;
    FirstCount = SecondCount = FirstNextCount = SecondNextCount = 0;
  }

  void clearTerminal() {
    Terminal = false;
    TailOffset = TailAddress = TailLength = 0;
    InstructionDataOffset = InstructionDataAddress = 0;
    ProgramIDOffset = ProgramIDAddress = 0;
  }

  void clearCursor() {
    HeaderOffset = HeaderAddress = Marker = DataLength = DataAddress = 0;
    OffsetPlusLength = OffsetBeforeAlign = OffsetAligned = 0;
    BeforeNextEight = 0;
    NextHeaderOffset = 0;
    Original = Duplicate = false;
    clearTerminal();
  }

  void meet(const CheckedCountIndex &Other) {
    const auto Ready = [](const CheckedCountIndex &Index) {
      if (!Index.PendingFirst || !Index.PendingSecond)
        return false;
      return Index.HeapCursorStage == ReadyStage ||
             (Index.HeapCursorStage == 72 && Index.FreshFirstCount &&
              Index.FreshSecondCount) ||
             (Index.HeapCursorStage == 0 && Index.PairedEarlier &&
              Index.BorrowFirstUpdated && Index.BorrowSecondUpdated);
    };
    const bool BothReady = Ready(*this) && Ready(Other);
    Current &= Other.Current;
    Next &= Other.Next;
    Earlier &= Other.Earlier;
    First &= Other.First;
    CurrentSpills.meet(Other.CurrentSpills);
    NextSpills.meet(Other.NextSpills);
    EarlierSpills.meet(Other.EarlierSpills);
    HeaderOffset &= Other.HeaderOffset;
    HeaderAddress &= Other.HeaderAddress;
    Marker &= Other.Marker;
    DataLength &= Other.DataLength;
    DataAddress &= Other.DataAddress;
    OffsetPlusLength &= Other.OffsetPlusLength;
    OffsetBeforeAlign &= Other.OffsetBeforeAlign;
    OffsetAligned &= Other.OffsetAligned;
    BeforeNextEight &= Other.BeforeNextEight;
    NextHeaderOffset &= Other.NextHeaderOffset;
    Original &= Other.Original;
    Duplicate &= Other.Duplicate;
    Terminal &= Other.Terminal;
    TailOffset &= Other.TailOffset;
    TailAddress &= Other.TailAddress;
    TailLength &= Other.TailLength;
    InstructionDataOffset &= Other.InstructionDataOffset;
    InstructionDataAddress &= Other.InstructionDataAddress;
    ProgramIDOffset &= Other.ProgramIDOffset;
    ProgramIDAddress &= Other.ProgramIDAddress;
    if (!Terminal)
      clearTerminal();
    if (ArrayBase != Other.ArrayBase)
      clearPrefix();
    else {
      InitializedPrefix &= Other.InitializedPrefix;
      KeyPointerPrefix &= Other.KeyPointerPrefix;
      PendingKeyPointer &= Other.PendingKeyPointer;
      KeyPointer &= Other.KeyPointer;
      PrefixBooleanFields &= Other.PrefixBooleanFields;
      PendingBooleanFields &= Other.PendingBooleanFields;
      PrefixBoxFields &= Other.PrefixBoxFields;
      PendingBoxFields &= Other.PendingBoxFields;
      FreshBoxFields &= Other.FreshBoxFields;
      PendingInputPointer &= Other.PendingInputPointer;
      InputPointer &= Other.InputPointer;
      InputPointerSpills.meet(Other.InputPointerSpills);
      ArrayBaseRegisters &= Other.ArrayBaseRegisters;
      ArrayBaseSpills.meet(Other.ArrayBaseSpills);
      HeapCursorEnvelope &= Other.HeapCursorEnvelope;
      if (RecordCommittedForNext != Other.RecordCommittedForNext)
        clearPrefix();
      if (HeapCursorStage != Other.HeapCursorStage) {
        if (BothReady && HeapCursorEnvelope)
          HeapCursorStage = ReadyStage;
        else
          HeapCursorEnvelope = false;
      }
      FreshFirst = FreshFirst == Other.FreshFirst ? FreshFirst : std::nullopt;
      FreshSecond =
          FreshSecond == Other.FreshSecond ? FreshSecond : std::nullopt;
      FreshFirstRegisters &= Other.FreshFirstRegisters;
      FreshSecondRegisters &= Other.FreshSecondRegisters;
      FreshFirstSpills.meet(Other.FreshFirstSpills);
      FreshFirstCount &= Other.FreshFirstCount;
      FreshSecondCount &= Other.FreshSecondCount;
      PendingFirst &= Other.PendingFirst;
      PendingSecond &= Other.PendingSecond;
      ScaledCurrent &= Other.ScaledCurrent;
      ScaledEarlier &= Other.ScaledEarlier;
      CurrentRecord &= Other.CurrentRecord;
      EarlierRecord &= Other.EarlierRecord;
      for (unsigned R = 0; R < kRegisterCount; ++R)
        EarlierRecordSources[R] &= Other.EarlierRecordSources[R];
      FirstEarlierScale &= Other.FirstEarlierScale;
      PairedEarlier &= Other.PairedEarlier;
      BorrowFirstUpdated &= Other.BorrowFirstUpdated;
      BorrowSecondUpdated &= Other.BorrowSecondUpdated;
      FirstBox &= Other.FirstBox;
      SecondBox &= Other.SecondBox;
      FirstCount &= Other.FirstCount;
      SecondCount &= Other.SecondCount;
      FirstNextCount &= Other.FirstNextCount;
      SecondNextCount &= Other.SecondNextCount;
    }
  }

  void afterCall(const MemoryEffects &Effects,
                 const std::array<ProvenValueSet, kRegisterCount> &Registers,
                 const SBFProgram &Program, unsigned ClobberedRegisters,
                 bool ExactHeapBump = false) {
    const uint16_t Clobbered = (uint16_t{1} << ClobberedRegisters) - 1;
    Current &= ~Clobbered;
    Next &= ~Clobbered;
    Earlier &= ~Clobbered;
    HeaderOffset &= ~Clobbered;
    HeaderAddress &= ~Clobbered;
    Marker &= ~Clobbered;
    DataLength &= ~Clobbered;
    DataAddress &= ~Clobbered;
    OffsetPlusLength &= ~Clobbered;
    OffsetBeforeAlign &= ~Clobbered;
    OffsetAligned &= ~Clobbered;
    BeforeNextEight &= ~Clobbered;
    NextHeaderOffset &= ~Clobbered;
    TailOffset &= ~Clobbered;
    TailAddress &= ~Clobbered;
    TailLength &= ~Clobbered;
    InstructionDataOffset &= ~Clobbered;
    InstructionDataAddress &= ~Clobbered;
    ProgramIDOffset &= ~Clobbered;
    ProgramIDAddress &= ~Clobbered;
    ScaledCurrent &= ~Clobbered;
    ScaledEarlier &= ~Clobbered;
    CurrentRecord &= ~Clobbered;
    EarlierRecord &= ~Clobbered;
    ArrayBaseRegisters &= ~Clobbered;
    FirstBox &= ~Clobbered;
    SecondBox &= ~Clobbered;
    FirstCount &= ~Clobbered;
    SecondCount &= ~Clobbered;
    FirstNextCount &= ~Clobbered;
    SecondNextCount &= ~Clobbered;
    FreshFirstRegisters &= ~Clobbered;
    FreshSecondRegisters &= ~Clobbered;
    InputPointer &= ~Clobbered;
    KeyPointer &= ~Clobbered;
    FirstEarlierScale &= ~Clobbered;
    for (auto &Sources : EarlierRecordSources)
      Sources &= ~Clobbered;
    if (!FirstBox || !SecondBox)
      PairedEarlier = false;
    const auto Invalidate = [&](StoredRegisterMemory &Spills) {
      if (ExactHeapBump) {
        // These markers were created only after the array base was certified.
        // Any store that could reach the heap cursor word cleared that
        // certification; all surviving markers are outside that word. The
        // authenticated allocator has no other guest write.
        return;
      }
      ScratchState Scratch;
      Scratch.Values = std::move(Spills);
      Effects.invalidate(Scratch, Registers, Program);
      Spills = std::move(Scratch.Values);
    };
    Invalidate(CurrentSpills);
    Invalidate(NextSpills);
    Invalidate(EarlierSpills);
    Invalidate(ArrayBaseSpills);
    Invalidate(FreshFirstSpills);
    Invalidate(InputPointerSpills);
  }

  bool operator==(const CheckedCountIndex &) const = default;
};

// Only the checked account walk constructs this cursor. Most CFG states and
// summaries have none. Engaged copies own independent spill maps so meeting or
// invalidating one predecessor cannot change another.
class CheckedCursor {
public:
  CheckedCursor() = default;
  CheckedCursor(const CheckedCursor &Other)
      : Value(Other ? std::make_unique<CheckedCountIndex>(*Other) : nullptr) {}
  CheckedCursor(CheckedCursor &&) noexcept = default;
  CheckedCursor &operator=(CheckedCursor Other) noexcept {
    Value = std::move(Other.Value);
    return *this;
  }

  explicit operator bool() const { return static_cast<bool>(Value); }
  CheckedCountIndex *operator->() { return Value.get(); }
  const CheckedCountIndex *operator->() const { return Value.get(); }
  CheckedCountIndex &operator*() { return *Value; }
  const CheckedCountIndex &operator*() const { return *Value; }
  void emplace() { Value = std::make_unique<CheckedCountIndex>(); }
  void reset() { Value.reset(); }
  bool operator==(const CheckedCursor &Other) const {
    return Value && Other.Value ? *Value == *Other.Value
                                : !Value && !Other.Value;
  }

private:
  std::unique_ptr<CheckedCountIndex> Value;
};

struct ContextState {
  std::array<ProvenValueSet, kRegisterCount> Registers{};
  ScratchState Scratch;
  // Seeded only at the checked program entry. This must-fact says the input
  // bytes still equal their validated entry values at the current point.
  // A possibly overlapping write clears it; a complete callee summary may
  // retain it after proving no net change to those bytes.
  bool ValidatedInputBytesIntact : 1 = false;
  // The account header walk needs markers and data_len fields, but an
  // original-length store to the current header does not change that layout.
  bool ValidatedInputLayoutIntact : 1 = false;
  // The count word has a narrower epoch than the whole serialization. A
  // program may update account contents or original_data_len while keeping
  // this validated word unchanged.
  bool ValidatedInputCountWordIntact : 1 = false;
  bool ValidatedInputHasAccount : 1 = false;
  bool ValidatedInputEmpty : 1 = false;
  // Function-local provenance for the validated account-count load. A branch
  // excluding zero establishes that the first checked account header exists.
  // The relation never crosses a summary input boundary.
  uint16_t ValidatedAccountCountCarriers = 0;
  // Full-width copies of 48 times this same, still validated account count.
  // The allocation extent is needed before giving every record a heap bound.
  uint16_t ValidatedArraySizeCarriers = 0;
  StoredRegisterMemory ValidatedAccountCountSpills;
  // A non-null result of the exact checked bump helper, called while the
  // validated count and fresh heap word are intact. This is function-local:
  // the later zero-index initialization still has to identify its stored
  // array base with the returned value and the current heap word.
  std::optional<RegisterValue> CertifiedArrayAllocation;
  CheckedCursor CheckedIndex;
  std::optional<CompletedArrayPrefix> CompletedPrefix;
  std::array<ProvenValueSet, kRegisterCount> Origins{};
  ScratchState OriginScratch;
  MemoryPostconditions Postconditions;
  std::array<std::optional<size_t>, kRegisterCount> InputExpressions{};
  // Private expression IDs, never VM values. The canonical typed-cell owner
  // supplies full-width store, overlap and coordinate invalidation semantics.
  StoredRegisterMemory InputSpills;
  MemoryEffects InputWrites;
  std::optional<TaggedMemory> Tagged;
  // Captures introduced by this invocation on any path reaching this state.
  // A missing field of an already introduced capture is unknown. A capture
  // absent from the other path has no value there, so its own fields can stay
  // conditional on the surviving pointer. This never proves non-aliasing.
  std::vector<uint64_t> DefinedCaptures;
  // One scalar return, exactly {null, captured value}, with conditional stores
  // of that identity. Copies retain the relation until their next definition.
  // A null branch removes a name only if its definition was also conditional.
  std::optional<NullableCapture> Nullable;
  std::optional<ScalarPredicate> Predicate;
  // A finite must-fact domain. No numeric interval is retained for an otherwise
  // unknown scalar, including a guarded product that cannot wrap to zero.
  uint16_t NonzeroRegisters = 0;
  // Private full-word nonzero markers, not the stored VM bits. Canonical
  // typed memory owns address alternatives, overlap and may-alias invalidation.
  StoredRegisterMemory NonzeroSpills;

  void forgetScalarRegisters(uint16_t Written) {
    NonzeroRegisters &= ~Written;
    if (!Predicate)
      return;
    if (Predicate->operands() & Written) {
      Predicate.reset();
    } else {
      Predicate->Positive &= ~Written;
      Predicate->Negative &= ~Written;
      Predicate->LeftAliases &= ~Written;
      Predicate->RightAliases &= ~Written;
    }
  }

  bool definesCapture(uint64_t Capture) const {
    return std::binary_search(DefinedCaptures.begin(), DefinedCaptures.end(),
                              Capture);
  }

  void defineCapture(uint64_t Capture) {
    const auto Position = std::lower_bound(DefinedCaptures.begin(),
                                           DefinedCaptures.end(), Capture);
    if (Position == DefinedCaptures.end() || *Position != Capture)
      DefinedCaptures.insert(Position, Capture);
  }

  ContextState() = default;
  ContextState(const MachineState &State) : Scratch(State.Scratch) {
    Scratch.Memory.clear();
    for (unsigned R = 0; R < kRegisterCount; ++R)
      Registers[R] = State.Registers[R];
  }

  bool operator==(const ContextState &) const = default;

  RegisterState scalarRegisters() const {
    RegisterState Scalar;
    for (unsigned R = 0; R < kRegisterCount; ++R)
      Scalar[R] = Registers[R].singleton();
    return Scalar;
  }

  void join(const ContextState &Other, const SBFProgram &Program,
            const std::shared_ptr<const StoredMemoryCoordinates> &Coordinates,
            MemoryPostconditions::ExpressionJoin MergeExpression = nullptr) {
    ValidatedInputBytesIntact &= Other.ValidatedInputBytesIntact;
    ValidatedInputLayoutIntact &= Other.ValidatedInputLayoutIntact;
    ValidatedInputCountWordIntact &= Other.ValidatedInputCountWordIntact;
    ValidatedAccountCountCarriers &= Other.ValidatedAccountCountCarriers;
    ValidatedArraySizeCarriers &= Other.ValidatedArraySizeCarriers;
    ValidatedInputHasAccount &= Other.ValidatedInputHasAccount;
    ValidatedInputEmpty &= Other.ValidatedInputEmpty;
    ValidatedAccountCountSpills.meet(Other.ValidatedAccountCountSpills);
    if (CertifiedArrayAllocation != Other.CertifiedArrayAllocation)
      CertifiedArrayAllocation.reset();
    if (CheckedIndex && Other.CheckedIndex)
      CheckedIndex->meet(*Other.CheckedIndex);
    else
      CheckedIndex.reset();
    if (CompletedPrefix && Other.CompletedPrefix &&
        CompletedPrefix->ArraySource == Other.CompletedPrefix->ArraySource)
      CompletedPrefix->meet(*Other.CompletedPrefix, DefinedCaptures,
                            Other.DefinedCaptures);
    else
      CompletedPrefix.reset();
    if (!ValidatedInputCountWordIntact) {
      ValidatedAccountCountCarriers = 0;
      ValidatedArraySizeCarriers = 0;
      ValidatedInputHasAccount = false;
      ValidatedInputEmpty = false;
      ValidatedAccountCountSpills.clear();
      CheckedIndex.reset();
    }
    if (CheckedIndex && !ValidatedInputLayoutIntact)
      CheckedIndex->clearCursor();
    if (!ValidatedInputLayoutIntact)
      ValidatedInputEmpty = false;
    if (!ValidatedInputCountWordIntact || !ValidatedInputLayoutIntact) {
      CertifiedArrayAllocation.reset();
      if (CheckedIndex)
        CheckedIndex->clearPrefix();
    }
    NonzeroRegisters &= Other.NonzeroRegisters;
    NonzeroSpills.meet(Other.NonzeroSpills);
    if (Predicate && Other.Predicate &&
        Predicate->sameCondition(*Other.Predicate->Comparison)) {
      const auto Left = Predicate->carriers(Registers);
      const auto Right = Other.Predicate->carriers(Other.Registers);
      Predicate->Positive = Left.first & Right.first;
      Predicate->Negative = Left.second & Right.second;
      Predicate->LeftAliases &= Other.Predicate->LeftAliases;
      Predicate->RightAliases &= Other.Predicate->RightAliases;
      if (Predicate->Taken != Other.Predicate->Taken)
        Predicate->Taken.reset();
    } else {
      Predicate.reset();
    }
    const auto IsNull = [](const ContextState &State) {
      const auto Value = State.Registers[0].singleton();
      return Value.ValueKind == RegisterValue::Kind::Constant &&
             Value.Value == 0;
    };
    const auto ReturnFacts =
        [&](const ContextState &State) -> std::optional<NullableCapture> {
      if (State.Nullable && (State.Nullable->Registers & registerBit(0)))
        return State.Nullable;
      const auto Value = State.Registers[0].singleton();
      const auto Bounds = State.Scratch.Values.valueRange(Value);
      if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress || !Bounds ||
          !Bounds->Lower)
        return std::nullopt;
      NullableCapture Facts{Value, registerBit(0), true, {}, {}};
      Facts.Bounds = Bounds;
      Facts.Values.setCoordinates(Coordinates);
      Facts.Values.refineCapturedRange(Value, *Bounds);
      Facts.Values.refineCapturedRanges(State.Scratch.Values);
      Facts.Values.includeCells(State.Scratch.Values, [&](const auto &Address) {
        return State.Scratch.Values.readValues(Address).singleton() == Value;
      });
      State.Postconditions.visitValues(
          [&](const auto &Address, const auto &Stored, auto) {
            if (Stored.singleton() == Value)
              Facts.Postconditions.store(Address, sizeof(uint64_t), Stored,
                                         &Program);
          });
      return Facts;
    };
    if (Nullable && Other.Nullable &&
        Nullable->Value == Other.Nullable->Value) {
      Nullable->Registers &= Other.Nullable->Registers;
      Nullable->ConditionalDefinition &= Other.Nullable->ConditionalDefinition;
      Nullable->Values.joinValues(Other.Nullable->Values);
      Nullable->Postconditions.meet(Other.Nullable->Postconditions);
      if (Nullable->Bounds && Other.Nullable->Bounds) {
        Nullable->Bounds->Lower =
            std::min(Nullable->Bounds->Lower, Other.Nullable->Bounds->Lower);
        Nullable->Bounds->Upper =
            std::max(Nullable->Bounds->Upper, Other.Nullable->Bounds->Upper);
      } else {
        Nullable->Bounds.reset();
      }
      if (!Nullable->Registers)
        Nullable.reset();
    } else if (IsNull(*this) || IsNull(Other)) {
      const auto &Zero = IsNull(*this) ? *this : Other;
      auto Facts = ReturnFacts(IsNull(*this) ? Other : *this);
      if (Facts) {
        Facts->Registers = registerBit(0);
        Facts->ConditionalDefinition &=
            !Zero.definesCapture(Facts->Value.Value);
      }
      Nullable = std::move(Facts);
    } else if (Nullable || Other.Nullable) {
      auto Left = ReturnFacts(*this);
      auto Right = ReturnFacts(Other);
      if (Left && Right && Left->Value == Right->Value) {
        Left->Registers = registerBit(0);
        Left->ConditionalDefinition &= Right->ConditionalDefinition;
        Left->Values.joinValues(Right->Values);
        Left->Postconditions.meet(Right->Postconditions);
        if (Left->Bounds && Right->Bounds) {
          Left->Bounds->Lower =
              std::min(Left->Bounds->Lower, Right->Bounds->Lower);
          Left->Bounds->Upper =
              std::max(Left->Bounds->Upper, Right->Bounds->Upper);
        } else {
          Left->Bounds.reset();
        }
        Nullable = std::move(Left);
      } else {
        Nullable.reset();
      }
    }
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if (InputExpressions[R] != Other.InputExpressions[R])
        InputExpressions[R] =
            MergeExpression
                ? MergeExpression(Origins[R], InputExpressions[R],
                                  Other.Origins[R], Other.InputExpressions[R])
                : std::nullopt;
    for (unsigned R = 0; R < kRegisterCount; ++R)
      Registers[R].join(Other.Registers[R], Coordinates->Addresses.get());
    for (unsigned R = 0; R < kRegisterCount; ++R)
      Origins[R].join(Other.Origins[R], Coordinates->Addresses.get());
    Scratch.Memory.meet(Other.Scratch.Memory);
    joinDefinedObjectFields(Scratch.Values, DefinedCaptures,
                            Other.Scratch.Values, Other.DefinedCaptures);
    for (const auto Capture : Other.DefinedCaptures)
      defineCapture(Capture);
    OriginScratch.meet(Other.OriginScratch);
    Postconditions.meet(Other.Postconditions, MergeExpression);
    InputSpills.meet(Other.InputSpills);
    InputWrites.include(Other.InputWrites, symbolicInputs(), Program);
    if (!Tagged || !Other.Tagged || Tagged->Address != Other.Tagged->Address ||
        Tagged->Width != Other.Tagged->Width ||
        Tagged->Cases.size() != Other.Tagged->Cases.size() ||
        !std::equal(
            Tagged->Cases.begin(), Tagged->Cases.end(),
            Other.Tagged->Cases.begin(),
            [](const auto &A, const auto &B) { return A.Tags == B.Tags; })) {
      Tagged.reset();
    } else {
      Tagged->Registers &= Other.Tagged->Registers;
      const bool SameDefinitions =
          Tagged->ConditionalCaptures == Other.Tagged->ConditionalCaptures;
      if (!SameDefinitions)
        Tagged->ConditionalCaptures.clear();
      for (size_t I = 0; I < Tagged->Cases.size(); ++I) {
        if (SameDefinitions)
          joinDefinedObjectFields(Tagged->Cases[I].Values,
                                  Tagged->Cases[I].DefinedCaptures,
                                  Other.Tagged->Cases[I].Values,
                                  Other.Tagged->Cases[I].DefinedCaptures);
        else
          Tagged->Cases[I].Values.joinValues(Other.Tagged->Cases[I].Values);
        Tagged->Cases[I].Postconditions.meet(
            Other.Tagged->Cases[I].Postconditions, MergeExpression);
        meetTaggedBorrowCells(Tagged->Cases[I], Other.Tagged->Cases[I]);
        auto &Captures = Tagged->Cases[I].DefinedCaptures;
        if (SameDefinitions) {
          for (uint64_t Capture : Other.Tagged->Cases[I].DefinedCaptures) {
            const auto Position =
                std::lower_bound(Captures.begin(), Captures.end(), Capture);
            if (Position == Captures.end() || *Position != Capture)
              Captures.insert(Position, Capture);
          }
        } else {
          Captures.clear();
        }
      }
    }
  }
};

llvm::ArrayRef<RegisterValue> possibleValues(const ProvenValueSet &Values);

ProvenValueSet translateFrameValues(const ProvenValueSet &Values,
                                    std::optional<int64_t> Delta) {
  if (Delta && *Delta == 0)
    return Values;
  std::optional<ProvenValueSet> Result;
  for (auto Value : Values.values()) {
    if (Value.ValueKind == RegisterValue::Kind::StackAddress) {
      int64_t Offset;
      if (!Delta || llvm::AddOverflow(Value.Offset, *Delta, Offset))
        return {};
      Value.Offset = Offset;
    }
    if (!Result)
      Result = Value;
    else
      Result->join(Value);
  }
  return Result.value_or(ProvenValueSet{});
}

bool translateFrameInput(ContextState &State, int64_t Delta) {
  for (const auto &Register : State.Registers)
    for (const auto &Value : Register.values()) {
      int64_t Offset;
      if (Value.ValueKind == RegisterValue::Kind::StackAddress &&
          llvm::AddOverflow(Value.Offset, Delta, Offset))
        return false;
    }
  if (!State.Scratch.Values.translateFrameCoordinates(Delta))
    return false;
  if (State.CompletedPrefix &&
      !State.CompletedPrefix->Cells.translateFrameCoordinates(Delta))
    State.CompletedPrefix.reset();
  if (State.CompletedPrefix) {
    const auto Array =
        translateFrameValues(State.CompletedPrefix->ArraySource, Delta)
            .singleton();
    if (Array.ValueKind == RegisterValue::Kind::Unknown)
      State.CompletedPrefix.reset();
    else
      State.CompletedPrefix->ArraySource = Array;
  }
  for (auto &Register : State.Registers)
    Register = translateFrameValues(Register, Delta);
  return true;
}

void rebaseReturnedFrame(StoredRegisterMemory &Memory,
                         std::optional<int64_t> Delta) {
  if (!Delta || !Memory.translateFrameCoordinates(*Delta))
    Memory.discardFrameCoordinates();
}

ProvenValueSet
mapSymbolicValues(const ProvenValueSet &Input,
                  llvm::function_ref<RegisterValue(RegisterValue)> Map) {
  std::optional<ProvenValueSet> Result;
  for (auto Value : Input.values()) {
    if (Value.ValueKind == RegisterValue::Kind::SymbolicAddress)
      Value = Map(Value);
    if (!Result)
      Result = Value;
    else
      Result->join(Value);
  }
  return Result.value_or(ProvenValueSet{});
}

// The caller proves that the replaced name is absent on the other incoming
// path. This is a path-local rename, never a no-alias claim about two objects.
void renameCapturedValue(ContextState &State, uint64_t From, uint64_t To) {
  if (From == To)
    return;
  const auto Rename = [&](RegisterValue Value) {
    if (Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
        Value.Value == From)
      Value.Value = To;
    return Value;
  };
  const auto RenameDefinitions = [&](std::vector<uint64_t> &Definitions) {
    for (auto &ID : Definitions)
      if (ID == From)
        ID = To;
    llvm::sort(Definitions);
    Definitions.erase(std::unique(Definitions.begin(), Definitions.end()),
                      Definitions.end());
  };
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    State.Registers[R] = mapSymbolicValues(State.Registers[R], Rename);
    State.Origins[R] = mapSymbolicValues(State.Origins[R], Rename);
  }
  State.Scratch.Values.renameCapture(From, To);
  State.OriginScratch.Values.renameCapture(From, To);
  State.InputSpills.renameCapture(From, To);
  State.ValidatedAccountCountSpills.renameCapture(From, To);
  if (State.CertifiedArrayAllocation)
    *State.CertifiedArrayAllocation = Rename(*State.CertifiedArrayAllocation);
  if (State.CheckedIndex) {
    if (State.CheckedIndex->ArrayBase)
      *State.CheckedIndex->ArrayBase = Rename(*State.CheckedIndex->ArrayBase);
    if (State.CheckedIndex->FreshFirst)
      *State.CheckedIndex->FreshFirst = Rename(*State.CheckedIndex->FreshFirst);
    if (State.CheckedIndex->FreshSecond)
      *State.CheckedIndex->FreshSecond =
          Rename(*State.CheckedIndex->FreshSecond);
    State.CheckedIndex->CurrentSpills.renameCapture(From, To);
    State.CheckedIndex->NextSpills.renameCapture(From, To);
    State.CheckedIndex->EarlierSpills.renameCapture(From, To);
    State.CheckedIndex->ArrayBaseSpills.renameCapture(From, To);
    State.CheckedIndex->FreshFirstSpills.renameCapture(From, To);
    State.CheckedIndex->InputPointerSpills.renameCapture(From, To);
  }
  if (State.CompletedPrefix) {
    State.CompletedPrefix->Cells.renameCapture(From, To);
    State.CompletedPrefix->ArraySource =
        Rename(State.CompletedPrefix->ArraySource);
    auto &ArrayBases = State.CompletedPrefix->NonemptyArrayBases;
    for (auto &Capture : ArrayBases)
      if (Capture == From)
        Capture = To;
    llvm::sort(ArrayBases);
    ArrayBases.erase(std::unique(ArrayBases.begin(), ArrayBases.end()),
                     ArrayBases.end());
    if (State.CompletedPrefix->HeapFence)
      *State.CompletedPrefix->HeapFence =
          Rename(*State.CompletedPrefix->HeapFence);
    if (State.CompletedPrefix->Allocation) {
      auto &Captures = State.CompletedPrefix->Allocation->Captures;
      for (auto &Capture : Captures)
        if (Capture == From)
          Capture = To;
      llvm::sort(Captures);
      Captures.erase(std::unique(Captures.begin(), Captures.end()),
                     Captures.end());
    }
    auto &Saved = State.CompletedPrefix->SavedAllocations;
    for (auto &Entry : Saved)
      if (Entry.Capture == From)
        Entry.Capture = To;
    llvm::sort(Saved, [](const auto &Left, const auto &Right) {
      return std::tie(Left.Capture, Left.BaseOffset) <
             std::tie(Right.Capture, Right.BaseOffset);
    });
    auto Out = Saved.begin();
    for (auto It = Saved.begin(); It != Saved.end(); ++It)
      if (Out != Saved.begin() && (Out - 1)->Capture == It->Capture &&
          (Out - 1)->BaseOffset == It->BaseOffset)
        (Out - 1)->MinimumBytes =
            std::max((Out - 1)->MinimumBytes, It->MinimumBytes);
      else
        *Out++ = *It;
    Saved.erase(Out, Saved.end());
    auto &Orders = State.CompletedPrefix->AllocationOrders;
    for (auto &Fact : Orders) {
      if (Fact.NewCapture == From)
        Fact.NewCapture = To;
      if (Fact.EarlierCapture == From)
        Fact.EarlierCapture = To;
    }
    std::erase_if(Orders, [](const auto &Fact) {
      return Fact.NewCapture == Fact.EarlierCapture;
    });
    llvm::sort(Orders);
    Orders.erase(std::unique(Orders.begin(), Orders.end()), Orders.end());
    State.CompletedPrefix->pruneAllocationOrders();
  }
  State.NonzeroSpills.renameCapture(From, To);
  State.Postconditions.transformSymbols(Rename);
  RenameDefinitions(State.DefinedCaptures);
  if (State.Nullable) {
    State.Nullable->Value = Rename(State.Nullable->Value);
    State.Nullable->Values.renameCapture(From, To);
    State.Nullable->Postconditions.transformSymbols(Rename);
  }
  if (State.Tagged) {
    State.Tagged->Address = Rename(State.Tagged->Address);
    RenameDefinitions(State.Tagged->ConditionalCaptures);
    for (auto &Case : State.Tagged->Cases) {
      Case.Tags = mapSymbolicValues(Case.Tags, Rename);
      Case.Values.renameCapture(From, To);
      Case.BorrowCells.renameCapture(From, To);
      if (Case.BorrowArraySource && Case.BorrowArraySource->ValueKind ==
                                        RegisterValue::Kind::SymbolicAddress)
        Case.BorrowArraySource = Rename(*Case.BorrowArraySource);
      Case.Postconditions.transformSymbols(Rename);
      RenameDefinitions(Case.DefinedCaptures);
    }
  }
}

void widenCapturedValues(ContextState &State,
                         const SymbolicAddressSpace &Addresses,
                         llvm::ArrayRef<CaptureDefinition> Definitions,
                         size_t Owner, size_t NextOrder,
                         llvm::ArrayRef<uint64_t> WordObjects) {
  State.Tagged.reset();
  State.Nullable.reset();
  State.Predicate.reset();
  State.NonzeroRegisters = 0;
  const auto Widen = [&](RegisterValue Value) {
    // Repeating a definition must cross an edge to its order or earlier.
    // An inner backedge cannot repeat an earlier definition. Keep that
    // identity while it carries full-word fields, matching the facts retained
    // at summary entries. Narrow-only buffers still widen.
    // Incoming names stay fixed throughout this invocation. Keeping either
    // identity does not preserve fields erased by may-alias writes.
    const auto &Definition = Definitions[Value.Value];

    const bool CheckedArrayBase =
        State.CheckedIndex && State.CheckedIndex->ArrayBase &&
        State.CheckedIndex->ArrayBase->ValueKind ==
            RegisterValue::Kind::SymbolicAddress &&
        State.CheckedIndex->ArrayBase->Value == Value.Value;

    if (Definition.Owner != Owner ||
        (Definition.BlockOrder < NextOrder &&
         (CheckedArrayBase ||
          std::binary_search(WordObjects.begin(), WordObjects.end(),
                             Value.Value))))
      return Value;
    // The same capture can have a narrower path-local bound than its shared
    // immutable enclosure, for example a checked allocation before a loop.
    // Widen its identity using that proved bound before dropping the local
    // capture relation at this backedge.
    const auto Local = State.Scratch.Values.valueRange(Value);
    const auto Range = Local ? Local : unsignedValueRange(Value, &Addresses);
    return Range ? unsignedRangeValue(*Range) : RegisterValue{};
  };
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    State.Registers[R] = mapSymbolicValues(State.Registers[R], Widen);
    State.Origins[R] = mapSymbolicValues(State.Origins[R], Widen);
  }
  State.OriginScratch.Values.transformSymbols(Widen);
  State.InputSpills.transformSymbols(Widen);
  State.ValidatedAccountCountSpills.transformSymbols(Widen);
  if (State.CertifiedArrayAllocation) {
    *State.CertifiedArrayAllocation = Widen(*State.CertifiedArrayAllocation);
    if (State.CertifiedArrayAllocation->ValueKind !=
        RegisterValue::Kind::SymbolicAddress)
      State.CertifiedArrayAllocation.reset();
  }
  if (State.CheckedIndex) {
    if (State.CheckedIndex->ArrayBase) {
      const auto Base = *State.CheckedIndex->ArrayBase;
      // This sidecar names the allocator result itself, not a surviving word
      // cell. Its immutable identity may cross an inner backedge even when a
      // conservative heap store erased every copied array cell. A definition
      // on that backedge can be re-executed and must still be dropped.
      if (Base.ValueKind != RegisterValue::Kind::SymbolicAddress ||
          (Definitions[Base.Value].Owner == Owner &&
           Definitions[Base.Value].BlockOrder >= NextOrder))
        State.CheckedIndex->clearPrefix();
    }
    for (auto *Value :
         {&State.CheckedIndex->FreshFirst, &State.CheckedIndex->FreshSecond})
      if (*Value) {
        **Value = Widen(**Value);
        if ((**Value).ValueKind != RegisterValue::Kind::SymbolicAddress)
          Value->reset();
      }
    State.CheckedIndex->CurrentSpills.transformSymbols(Widen);
    State.CheckedIndex->NextSpills.transformSymbols(Widen);
    State.CheckedIndex->EarlierSpills.transformSymbols(Widen);
    State.CheckedIndex->ArrayBaseSpills.transformSymbols(Widen);
    State.CheckedIndex->FreshFirstSpills.transformSymbols(Widen);
    State.CheckedIndex->InputPointerSpills.transformSymbols(Widen);
  }
  if (State.CompletedPrefix) {
    State.CompletedPrefix->Cells.transformSymbols(Widen);
    const auto Changed = [&](RegisterValue Value) {
      return Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
             Widen(Value) != Value;
    };
    if (Changed(State.CompletedPrefix->ArraySource))
      State.CompletedPrefix.reset();
    else {
      std::erase_if(
          State.CompletedPrefix->NonemptyArrayBases, [&](uint64_t Capture) {
            return Changed({RegisterValue::Kind::SymbolicAddress, Capture, 0});
          });
      if (State.CompletedPrefix->Allocation) {
        auto &Captures = State.CompletedPrefix->Allocation->Captures;
        std::erase_if(Captures, [&](uint64_t Capture) {
          return Changed({RegisterValue::Kind::SymbolicAddress, Capture, 0});
        });
        if (Captures.empty())
          State.CompletedPrefix->Allocation.reset();
      }
      std::erase_if(State.CompletedPrefix->SavedAllocations,
                    [&](const auto &Saved) {
                      return Changed({RegisterValue::Kind::SymbolicAddress,
                                      Saved.Capture, 0});
                    });
      State.CompletedPrefix->pruneAllocationOrders();
    }
  }
  State.NonzeroSpills.transformSymbols(Widen);
  State.Postconditions.transformSymbols(Widen);
  State.Scratch.Values.transformSymbols(Widen);
  // A numeric replacement no longer has a captured object identity. Its
  // definition must not make a later join treat a path without that identity
  // as another definition of the same object.
  std::erase_if(State.DefinedCaptures, [&](uint64_t ID) {
    return Widen({RegisterValue::Kind::SymbolicAddress, ID, 0}) !=
           RegisterValue{RegisterValue::Kind::SymbolicAddress, ID, 0};
  });
}

// Formal entry-relative origins and immutable captures name one value.
// Equal scalar ranges or independent finite alternatives do not prove equality.
bool hasValueIdentity(const RegisterValue &Origin) {
  return Origin.ValueKind == RegisterValue::Kind::StackAddress ||
         Origin.ValueKind == RegisterValue::Kind::SymbolicAddress;
}

// Heap-derived bounds qualify for a value identity even when their upper
// endpoint is outside the heap region. This names one runtime value; it proves
// neither that the value is mapped nor that it cannot alias another object.
bool hasHeapAddressLowerBound(uint64_t Lower) {
  return Lower >= kHeapStart && Lower < kHeapStart + kMemoryRegionSize;
}

// In an acyclic scalar replay, x - n > x is exactly the unsigned borrow
// test. Recover the missing result bound only when this block proves both
// operands still refer to that subtraction. Equal unknown values or ranges
// alone never establish this relationship.
llvm::Expected<bool>
refineSubtractionGuard(const MedBlock &Block, const MedInstructionIndex &Index,
                       size_t Successor, ContextState &State,
                       llvm::function_ref<llvm::Error()> Visit) {
  const auto *Branch = Index.find(Block.EndSlot - 1);
  if (!Branch || Branch->Width != kDoubleWordBitWidth ||
      Branch->Semantics.Source != OperandSourceKind::SourceRegister ||
      (Branch->Op != Operation::UGt && Branch->Op != Operation::ULe) ||
      Branch->Dst == Branch->Src || !State.Registers[Branch->Dst].unknown())
    return true;
  const MedInstruction *Subtract = nullptr;
  uint16_t Changed = 0;
  uint64_t Amount = 0;
  for (size_t Slot = Block.EndSlot - 1; Slot-- > Block.StartSlot;) {
    const auto *Instruction = Index.find(Slot);
    if (!Instruction)
      continue;
    if (auto Error = Visit())
      return std::move(Error);
    if (Instruction->Call != CallKind::None)
      return true;
    if (!Instruction->Semantics.WritesDestination)
      continue;
    if (Instruction->Dst != Branch->Dst) {
      Changed |= registerBit(Instruction->Dst);
      continue;
    }
    if (!Subtract) {
      if (Instruction->Op != Operation::Sub ||
          Instruction->Width != kDoubleWordBitWidth ||
          Instruction->Semantics.SwapOperands)
        return true;
      if (Instruction->Semantics.Source == OperandSourceKind::SourceRegister) {
        if (Instruction->Src == Branch->Dst ||
            (Changed & registerBit(Instruction->Src)))
          return true;
        const auto Value = State.Registers[Instruction->Src].singleton();
        if (Value.ValueKind != RegisterValue::Kind::Constant)
          return true;
        Amount = Value.Value;
      } else {
        Amount = normalizeImmediate(Instruction->Immediate,
                                    Instruction->Semantics.Immediate);
      }
      Subtract = Instruction;
      continue;
    }
    if (Instruction->Op != Operation::Mov ||
        Instruction->Width != kDoubleWordBitWidth ||
        Instruction->Semantics.Source != OperandSourceKind::SourceRegister ||
        Instruction->Src != Branch->Src || (Changed & registerBit(Branch->Src)))
      return true;
    const bool Borrow =
        (Successor == *Branch->BranchTarget) == (Branch->Op == Operation::UGt);
    if (Borrow && Amount == 0)
      return false;
    const auto Bounds =
        Borrow ? UnsignedValueRange{UINT64_MAX - Amount + 1, UINT64_MAX}
               : UnsignedValueRange{0, UINT64_MAX - Amount};
    State.Registers[Branch->Dst] = unsignedRangeValue(Bounds);
    State.Origins[Branch->Dst] = State.Registers[Branch->Dst];
    return true;
  }
  return true;
}

bool refinePredicateBranch(const MedInstruction &Branch, size_t Successor,
                           ContextState &State) {
  // A conditional jump to its own fallthrough selects neither outcome.
  if (*Branch.BranchTarget == Branch.Slot + Branch.SlotWidth)
    return true;
  const bool Taken = Successor == *Branch.BranchTarget;
  if (State.ValidatedInputCountWordIntact &&
      (State.ValidatedAccountCountCarriers & registerBit(Branch.Dst)) &&
      Branch.Width == kDoubleWordBitWidth &&
      Branch.Semantics.Source == OperandSourceKind::Immediate &&
      Branch.Immediate == 0 &&
      (Branch.Op == Operation::Eq || Branch.Op == Operation::Ne)) {
    const bool Nonzero = Taken == (Branch.Op == Operation::Ne);
    if (!Nonzero && State.ValidatedInputHasAccount)
      return false;
    State.ValidatedInputHasAccount = Nonzero;
    State.ValidatedInputEmpty = !Nonzero && State.ValidatedInputLayoutIntact;
  }
  if (State.ValidatedInputCountWordIntact && State.CheckedIndex &&
      Branch.Width == kDoubleWordBitWidth &&
      Branch.Semantics.Source == OperandSourceKind::SourceRegister) {
    const auto &Index = *State.CheckedIndex;
    const bool ComparesCurrentToCount =
        ((Index.Current & registerBit(Branch.Dst)) &&
         (State.ValidatedAccountCountCarriers & registerBit(Branch.Src))) ||
        ((State.ValidatedAccountCountCarriers & registerBit(Branch.Dst)) &&
         (Index.Current & registerBit(Branch.Src)));
    const bool ComparesEarlierToCount =
        ((Index.Earlier & registerBit(Branch.Dst)) &&
         (State.ValidatedAccountCountCarriers & registerBit(Branch.Src))) ||
        ((State.ValidatedAccountCountCarriers & registerBit(Branch.Dst)) &&
         (Index.Earlier & registerBit(Branch.Src)));
    if (State.ValidatedInputLayoutIntact && Index.Duplicate &&
        Branch.Op == Operation::UGt &&
        (Index.Current & registerBit(Branch.Dst)) &&
        (Index.Marker & registerBit(Branch.Src)) && !Taken)
      // The checked serializer rejects a repeated marker unless it names an
      // earlier record. This edge is unreachable for the current header.
      return false;
    if ((ComparesCurrentToCount || ComparesEarlierToCount) &&
        (Branch.Op == Operation::Eq || Branch.Op == Operation::Ne) &&
        Taken != (Branch.Op == Operation::Ne))
      return false;
    if (Taken && Branch.Op == Operation::UGt &&
        (Index.Current & registerBit(Branch.Dst))) {
      // The selected edge proves j<i<n. A comparison of i against its own
      // carrier has no taken edge.
      if (Index.Current & registerBit(Branch.Src))
        return false;
      State.CheckedIndex->Earlier |= registerBit(Branch.Src);
    }
    if (Taken && Branch.Op == Operation::UGt &&
        (State.ValidatedAccountCountCarriers & registerBit(Branch.Dst)) &&
        (Index.Next & registerBit(Branch.Src))) {
      auto &Promoted = *State.CheckedIndex;
      const uint16_t NextHeader = Promoted.NextHeaderOffset;
      Promoted.Current = Promoted.Next;
      Promoted.Next = 0;
      Promoted.Earlier = 0;
      Promoted.CurrentSpills = std::move(Promoted.NextSpills);
      Promoted.NextSpills.clear();
      Promoted.EarlierSpills.clear();
      Promoted.clearCursor();
      Promoted.HeaderOffset = NextHeader;
      Promoted.First = false;
      Promoted.RecordCommittedForNext = false;
    } else if (!Taken && Branch.Op == Operation::UGt &&
               State.ValidatedInputLayoutIntact && Index.ArrayBase &&
               Index.InitializedPrefix && Index.HeapCursorEnvelope &&
               Index.RecordCommittedForNext && Index.NextHeaderOffset &&
               (State.ValidatedAccountCountCarriers &
                registerBit(Branch.Dst)) &&
               (Index.Next & registerBit(Branch.Src))) {
      // The checked current index was below n before the nonwrapping +1.
      // Thus next<=n; the false n>next edge establishes next=n. Its cursor
      // is exactly the checked serializer's instruction-data length word.
      auto &Terminal = *State.CheckedIndex;
      Terminal.Terminal = true;
      Terminal.TailOffset = Terminal.NextHeaderOffset;
      const auto Frame = State.Registers[kFramePointerRegister].singleton();
      const auto ArrayCell = memoryAddress(Frame, -24);
      const auto CountCell = memoryAddress(Frame, -16);
      const RegisterValue Marker{RegisterValue::Kind::Constant, 1, 0};
      if (ArrayCell && CountCell &&
          Terminal.ArrayBaseSpills.readValues(*ArrayCell).singleton() ==
              Marker &&
          Terminal.NextSpills.readValues(*CountCell).singleton() == Marker) {
        CompletedArrayPrefix Complete;
        Complete.BoxFields = Terminal.PrefixBoxFields;
        Complete.KeyPointerFields = Terminal.KeyPointerPrefix;
        Complete.BooleanFields = Terminal.PrefixBooleanFields;
        Complete.HeapBelowArray = Terminal.HeapCursorEnvelope;
        Complete.Cells = Terminal.NextSpills;
        Complete.Cells.clear();
        Complete.ArraySource = *ArrayCell;
        if (Terminal.ArrayBase->ValueKind ==
                RegisterValue::Kind::SymbolicAddress &&
            Terminal.ArrayBase->Offset == 0)
          Complete.NonemptyArrayBases.push_back(Terminal.ArrayBase->Value);
        Complete.Cells.writeValues(*ArrayCell, Marker);
        Complete.Cells.writeValues(
            *CountCell, RegisterValue{RegisterValue::Kind::Constant, 2, 0});
        State.CompletedPrefix = std::move(Complete);
      }
      for (unsigned R = 0; R < kRegisterCount; ++R) {
        const uint16_t Bit = registerBit(R);
        std::optional<UnsignedValueRange> Bound;
        if (Terminal.Next & Bit)
          Bound = UnsignedValueRange{1, kMaxInstructionAccountCount};
        else if (Terminal.TailOffset & Bit)
          Bound = UnsignedValueRange{firstAccountOffset(),
                                     kMemoryRegionSize - sizeof(uint64_t) -
                                         kPubkeyByteCount};
        if (Bound && State.Registers[R].unknown()) {
          State.Registers[R] = unsignedRangeValue(*Bound);
          if (State.Origins[R].unknown())
            State.Origins[R] = State.Registers[R];
        }
      }
    }
  }
  if (State.ValidatedInputLayoutIntact && State.CheckedIndex &&
      Branch.Width == kDoubleWordBitWidth &&
      Branch.Semantics.Source == OperandSourceKind::Immediate &&
      normalizeImmediate(Branch.Immediate, Branch.Semantics.Immediate) ==
          kMaxInstructionAccountCount &&
      (State.CheckedIndex->Marker & registerBit(Branch.Dst)) &&
      (Branch.Op == Operation::Eq || Branch.Op == Operation::Ne)) {
    auto &Cursor = *State.CheckedIndex;
    Cursor.Original = Taken == (Branch.Op == Operation::Eq);
    Cursor.Duplicate = !Cursor.Original;
    if (Cursor.Duplicate)
      Cursor.BeforeNextEight |= Cursor.HeaderOffset;
  }
  if (State.Predicate && State.Predicate->sameCondition(Branch)) {
    if (State.Predicate->Taken && *State.Predicate->Taken != Taken)
      return false;
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      const uint16_t Bit = registerBit(R);
      if (!((State.Predicate->Positive | State.Predicate->Negative) & Bit))
        continue;
      const RegisterValue Value{
          RegisterValue::Kind::Constant,
          (State.Predicate->Positive & Bit) ? Taken : !Taken, 0};
      State.Registers[R] = Value;
      State.Origins[R] = Value;
      State.InputExpressions[R].reset();
    }
    State.Predicate->Taken = Taken;
  } else {
    State.Predicate.emplace(Branch, Taken);
  }
  const bool RegisterSource =
      Branch.Semantics.Source == OperandSourceKind::SourceRegister;
  const auto Right =
      RegisterSource
          ? State.Registers[Branch.Src].singleton()
          : RegisterValue{RegisterValue::Kind::Constant,
                          normalizeImmediate(Branch.Immediate,
                                             Branch.Semantics.Immediate),
                          0};
  if (Right.ValueKind == RegisterValue::Kind::Constant &&
      (!RegisterSource || Branch.Dst != Branch.Src) &&
      evaluateBranchCondition(Branch.Op, Branch.Width, 0, Right.Value) != Taken)
    State.NonzeroRegisters |= registerBit(Branch.Dst);
  const auto Left = State.Registers[Branch.Dst].singleton();
  if (RegisterSource && Branch.Dst != Branch.Src &&
      Left.ValueKind == RegisterValue::Kind::Constant &&
      evaluateBranchCondition(Branch.Op, Branch.Width, Left.Value, 0) != Taken)
    State.NonzeroRegisters |= registerBit(Branch.Src);
  return true;
}

/// Narrow only scalar, unsigned comparisons. Unknown scalars acquire bounds
/// here when the comparison constrains a potential heap address, a validated
/// ABIv1 count, or an acyclic fixed-cell replay. No ordinary integer-range
/// fixed point is added.
bool refineAddressBranch(const MedBlock &Block,
                         const MedInstructionIndex &Index, size_t Successor,
                         ContextState &State, const SBFProgram &Program,
                         const SymbolicAddressSpace &Addresses,
                         uint16_t ReturnCarriers,
                         bool PreserveCapturedIdentity = false,
                         bool RefineUnknownScalars = false) {
  const auto *Last = Index.find(Block.EndSlot - 1);
  if (!Last || Last->Semantics.Terminator != TerminatorKind::ConditionalJump)
    return true;
  if (*Last->BranchTarget == Last->Slot + Last->SlotWidth)
    return true;
  if (!refinePredicateBranch(*Last, Successor, State))
    return false;
  if (Last->Width != kDoubleWordBitWidth)
    return true;
  // Signed and unsigned ordering agree when both complete operands are
  // nonnegative. Keep the ordinary unsigned refinement on those edges so a
  // positive length guard also bounds an incrementing byte cursor.
  Operation Comparison = Last->Op;
  if (Comparison == Operation::SGt || Comparison == Operation::SGe ||
      Comparison == Operation::SLt || Comparison == Operation::SLe) {
    const auto Nonnegative = [&](unsigned Register) {
      const auto &Values = State.Registers[Register];
      return !Values.unknown() && !Values.values().empty() &&
             llvm::all_of(Values.values(), [&](RegisterValue Value) {
               const auto Range = State.Scratch.Values.valueRange(Value);
               return Range && Range->Upper <= INT64_MAX;
             });
    };
    const bool RightNonnegative =
        Last->Semantics.Source == OperandSourceKind::SourceRegister
            ? Nonnegative(Last->Src)
            : normalizeImmediate(Last->Immediate, Last->Semantics.Immediate) <=
                  INT64_MAX;
    if (Nonnegative(Last->Dst) && RightNonnegative) {
      switch (Comparison) {
      case Operation::SGt:
        Comparison = Operation::UGt;
        break;
      case Operation::SGe:
        Comparison = Operation::UGe;
        break;
      case Operation::SLt:
        Comparison = Operation::ULt;
        break;
      case Operation::SLe:
        Comparison = Operation::ULe;
        break;
      default:
        llvm_unreachable("checked signed comparison");
      }
    }
  }
  const bool RefineCheckedCount =
      State.ValidatedInputCountWordIntact &&
      Last->Semantics.Source == OperandSourceKind::SourceRegister &&
      (Comparison == Operation::UGt || Comparison == Operation::UGe ||
       Comparison == Operation::ULt || Comparison == Operation::ULe) &&
      (State.ValidatedAccountCountCarriers &
       (registerBit(Last->Dst) | registerBit(Last->Src)));
  const bool RefineScalarBounds = RefineUnknownScalars || RefineCheckedCount;
  const bool Taken = Successor == *Last->BranchTarget;
  const auto Refine = [&](unsigned Register, Operation Predicate,
                          uint64_t Constant) {
    if (!RefineScalarBounds && State.Registers[Register].unknown() &&
        (!(ReturnCarriers & registerBit(Register)) ||
         !hasHeapAddressLowerBound(Constant)))
      return true;
    std::optional<ProvenValueSet> Refined;
    bool Reachable = false;
    for (const auto &Value : possibleValues(State.Registers[Register])) {
      auto Bounds = State.Scratch.Values.valueRange(Value);
      if (!Bounds && Value.ValueKind != RegisterValue::Kind::Unknown)
        return true;
      const auto Before = Bounds.value_or(UnsignedValueRange{});
      auto Range = Before;
      std::optional<UnsignedValueRange> LowerPart;
      bool Possible = true;
      switch (Predicate) {
      case Operation::Eq:
      case Operation::Ne: {
        const bool Equal = Taken == (Predicate == Operation::Eq);
        if (Equal) {
          Possible = Constant >= Range.Lower && Constant <= Range.Upper;
          Range = {Constant, Constant};
        } else if (Range.Lower == Constant) {
          Possible = Range.Upper != Constant;
          if (Possible)
            ++Range.Lower;
        } else if (Range.Upper == Constant) {
          --Range.Upper;
        } else if (Range.Lower < Constant && Constant < Range.Upper) {
          // A tag excluded from the middle of a range needs both remaining
          // intervals. Keeping the original hull would let this path supply a
          // payload for the very tag its branch rejected.
          LowerPart = UnsignedValueRange{Range.Lower, Constant - 1};
          Range.Lower = Constant + 1;
        }
        break;
      }
      case Operation::UGt:
      case Operation::ULe:
        if (Taken == (Predicate == Operation::UGt)) {
          Possible = Constant != UINT64_MAX && Range.Upper > Constant;
          if (Possible)
            Range.Lower = std::max(Range.Lower, Constant + 1);
        } else {
          Possible = Range.Lower <= Constant;
          Range.Upper = std::min(Range.Upper, Constant);
        }
        break;
      case Operation::UGe:
      case Operation::ULt:
        if (Taken == (Predicate == Operation::UGe)) {
          Possible = Range.Upper >= Constant;
          Range.Lower = std::max(Range.Lower, Constant);
        } else {
          Possible = Constant != 0 && Range.Lower < Constant;
          if (Possible)
            Range.Upper = std::min(Range.Upper, Constant - 1);
        }
        break;
      default:
        return true;
      }
      if (!Possible)
        continue;
      Reachable = true;
      // A guard on one exact capture constrains all its affine aliases on this
      // path. A disjunction cannot constrain its unrelated alternatives, and a
      // split interval cannot be represented by the single local enclosure.
      const auto Include = [&](UnsignedValueRange Part) {
        const bool KeepIdentity =
            PreserveCapturedIdentity &&
            Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
            State.Registers[Register].values().size() == 1 && !LowerPart;
        if (KeepIdentity)
          State.Scratch.Values.refineCapturedRange(Value, Part);
        RegisterValue Narrowed =
            Part == Before || KeepIdentity ? Value : unsignedRangeValue(Part);
        if (!RefineScalarBounds &&
            Value.ValueKind == RegisterValue::Kind::Unknown &&
            Part.Lower < kHeapStart)
          Narrowed = {};
        if (!Refined)
          Refined = Narrowed;
        else
          Refined->join(Narrowed);
      };
      Include(Range);
      if (LowerPart)
        Include(*LowerPart);
    }
    if (Reachable) {
      // Splitting several intervals can exceed the existing alternative limit.
      // The incoming value remains sound on this edge and retains its bounds.
      if (Refined->unknown() && !State.Registers[Register].unknown())
        return true;
      const uint16_t ReturnAliases =
          State.Nullable && (State.Nullable->Registers & registerBit(Register))
              ? State.Nullable->Registers
              : 0;
      if (ReturnAliases) {
        const auto Value = Refined->singleton();
        if (Value.ValueKind == RegisterValue::Kind::Constant &&
            Value.Value == 0) {
          if (State.Nullable->ConditionalDefinition)
            std::erase(State.DefinedCaptures, State.Nullable->Value.Value);
          State.Nullable.reset();
        } else if (llvm::all_of(
                       Refined->values(), [&](const auto &Alternative) {
                         const auto Bounds =
                             unsignedValueRange(Alternative, &Addresses);
                         return Bounds && Bounds->Lower != 0 &&
                                Bounds->Lower <= Bounds->Upper;
                       })) {
          if (State.Nullable->Bounds)
            State.Scratch.Values.refineCapturedRange(State.Nullable->Value,
                                                     *State.Nullable->Bounds);
          State.Scratch.Values.refineCapturedRanges(State.Nullable->Values);
          State.Scratch.Values.includeCells(State.Nullable->Values,
                                            [](const auto &) { return true; });
          std::array<ProvenValueSet, kRegisterCount> Identity;
          const auto Inputs = symbolicInputs();
          for (unsigned R = 0; R < kRegisterCount; ++R)
            Identity[R] = Inputs[R];
          State.Postconditions.include(State.Nullable->Postconditions, Identity,
                                       Program);
          State.Nullable.reset();
        }
      }
      const auto Origin = State.Origins[Register].singleton();
      const bool ScalarOrigin =
          llvm::all_of(Refined->values(), [](const RegisterValue &Value) {
            return Value.ValueKind == RegisterValue::Kind::Constant ||
                   Value.ValueKind == RegisterValue::Kind::UnsignedRange ||
                   Value.ValueKind == RegisterValue::Kind::SymbolicAddress;
          });
      for (unsigned R = 0; R < kRegisterCount; ++R)
        if (R == Register || (ReturnAliases & registerBit(R)) ||
            (hasValueIdentity(Origin) &&
             State.Origins[R].singleton() == Origin)) {
          State.Registers[R] = *Refined;
          if (ScalarOrigin)
            State.Origins[R] = *Refined;
        }
      // A full-width store immediately before this comparison captured this
      // very register value. The guard narrows that cell as well, even when the
      // scalar has no equality identity. No alternate entry, intervening write,
      // changed base or truncated store can inherit this local witness.
      const auto *Stored =
          Last->Slot > Block.StartSlot ? Index.find(Last->Slot - 1) : nullptr;
      if (ScalarOrigin && Stored && Stored->Op == Operation::Store &&
          Stored->Form == OperandForm::StoreReg &&
          Stored->Width == kDoubleWordBitWidth && Stored->Src == Register &&
          Stored->Dst != Register) {
        if (const auto Address = memoryAddress(
                State.Registers[Stored->Dst].singleton(), Stored->Offset)) {
          State.Scratch.Values.writeValues(*Address, *Refined);
          State.OriginScratch.Values.writeValues(*Address, *Refined);
        }
        RegisterState Entry{};
        Entry[0] = State.Origins[Stored->Dst].singleton();
        const auto Origin = substituteOrigin(
            {RegisterValue::Kind::StackAddress, 1, Stored->Offset}, Entry,
            Program);
        if (Origin.ValueKind != RegisterValue::Kind::Unknown)
          State.Postconditions.store(Origin, sizeof(uint64_t), *Refined,
                                     &Program, &Addresses);
      }
    }
    return Reachable;
  };

  // Use the least restrictive endpoint of the opposite operand. For example,
  // x < {0, 1} implies x < 1; x > [4, 8] implies x > 4. Equality and inequality
  // still need a singleton: excluding every possible RHS would be unsound.
  const auto Bound = [&](unsigned Register,
                         Operation Predicate) -> std::optional<uint64_t> {
    const auto &Values = State.Registers[Register];
    const auto Single = Values.singleton();
    if (Single.ValueKind == RegisterValue::Kind::Constant)
      return Single.Value;
    bool Lower;
    switch (Predicate) {
    case Operation::UGt:
    case Operation::UGe:
      Lower = Taken;
      break;
    case Operation::ULt:
    case Operation::ULe:
      Lower = !Taken;
      break;
    default:
      return std::nullopt;
    }
    const std::optional<uint64_t> CheckedCountBound =
        State.ValidatedInputCountWordIntact &&
                (State.ValidatedAccountCountCarriers & registerBit(Register))
            ? std::optional<uint64_t>(Lower ? 0 : kMaxInstructionAccountCount)
            : std::nullopt;
    uint64_t Endpoint = Lower ? UINT64_MAX : 0;
    for (const auto &Value : possibleValues(Values)) {
      const auto Range = State.Scratch.Values.valueRange(Value);
      if (!Range)
        return CheckedCountBound;
      Endpoint = Lower ? std::min(Endpoint, Range->Lower)
                       : std::max(Endpoint, Range->Upper);
    }
    return CheckedCountBound && !Lower ? std::min(Endpoint, *CheckedCountBound)
                                       : Endpoint;
  };
  Operation Reverse = Comparison;
  switch (Reverse) {
  case Operation::UGt:
    Reverse = Operation::ULt;
    break;
  case Operation::UGe:
    Reverse = Operation::ULe;
    break;
  case Operation::ULt:
    Reverse = Operation::UGt;
    break;
  case Operation::ULe:
    Reverse = Operation::UGe;
    break;
  default:
    break;
  }
  const bool RegisterSource =
      Last->Semantics.Source == OperandSourceKind::SourceRegister;
  const auto LeftBound =
      RegisterSource
          ? Bound(Last->Src, Comparison)
          : normalizeImmediate(Last->Immediate, Last->Semantics.Immediate);
  // Snapshot both endpoints before either refinement updates affine aliases.
  const auto RightBound = RegisterSource && Last->Src != Last->Dst
                              ? Bound(Last->Dst, Reverse)
                              : std::nullopt;
  if ((LeftBound && !Refine(Last->Dst, Comparison, *LeftBound)) ||
      (RightBound && !Refine(Last->Src, Reverse, *RightBound)))
    return false;
  // A completed parser output pairs its array base and account count. A copy
  // of the count still names that original count while its marker survives.
  // On its nonzero edge the empty-array sentinel is impossible in every
  // marked copy of the array base, including an iterator descriptor.
  const bool SelectedNonzero = !RegisterSource && LeftBound &&
                               *LeftBound == 0 &&
                               ((Last->Op == Operation::Ne && Taken) ||
                                (Last->Op == Operation::Eq && !Taken));

  if (State.CompletedPrefix && State.CompletedPrefix->HeapBelowArray &&
      State.CompletedPrefix->Allocation && SelectedNonzero) {
    const auto &Allocation = *State.CompletedPrefix->Allocation;
    const auto Result = State.Registers[Last->Dst].singleton();
    const auto Range = State.Scratch.Values.valueRange(Result);
    if (Result.ValueKind == RegisterValue::Kind::SymbolicAddress &&
        Result.Offset == Allocation.BaseOffset && Range &&
        Range->Lower >= kHeapStart + sizeof(uint64_t) &&
        Range->Upper <= CheckedHeapTop &&
        std::binary_search(Allocation.Captures.begin(),
                           Allocation.Captures.end(), Result.Value))
      State.CompletedPrefix->HeapFence = Result;
  }
  if (State.CompletedPrefix && SelectedNonzero)
    State.CompletedPrefix->selectIteratorNonempty(Last->Dst);
  if (State.CompletedPrefix && State.CompletedPrefix->HeapBelowArray &&
      SelectedNonzero) {
    const auto &P = *State.CompletedPrefix;
    const bool OriginalCount = P.CountRegisters & registerBit(Last->Dst);
    const bool CoherentRemaining =
        P.Iterator && P.Iterator->Nonempty &&
        (P.Iterator->RemainingRegisters & registerBit(Last->Dst)) &&
        !P.Iterator->CursorStored && !P.Iterator->RemainingStored;
    if (OriginalCount || CoherentRemaining) {
      // The empty parser result could have any heap word. This guard proves
      // n>0. Each matched bump's success only decreases H, and its failure
      // leaves H untouched. Other writes to the cursor kill HeapBelowArray.
      constexpr UnsignedValueRange Bound{kHeapStart + sizeof(uint64_t),
                                         CheckedHeapTop - 48};
      auto &Memory = State.Scratch.Values;
      const auto &Old = Memory.readValues(kHeapStart);
      if (Old.unknown() || !llvm::all_of(Old.values(), [&](RegisterValue V) {
            const auto R = Memory.valueRange(V);
            return R && Bound.Lower <= R->Lower && R->Upper <= Bound.Upper;
          }))
        Memory.writeValues(kHeapStart, unsignedRangeValue(Bound));
    }
  }
  if (State.CompletedPrefix && SelectedNonzero &&
      ((State.CompletedPrefix->CountRegisters & registerBit(Last->Dst)) ||
       (State.CompletedPrefix->Iterator &&
        State.CompletedPrefix->Iterator->Nonempty &&
        (State.CompletedPrefix->Iterator->RemainingRegisters &
         registerBit(Last->Dst)) &&
        !State.CompletedPrefix->Iterator->CursorStored &&
        !State.CompletedPrefix->Iterator->RemainingStored))) {
    const auto &Complete = *State.CompletedPrefix;
    const RegisterValue ArrayMarker{RegisterValue::Kind::Constant, 1, 0};
    const RegisterValue CountMarker{RegisterValue::Kind::Constant, 2, 0};
    if (Complete.Cells.readValues(Complete.ArraySource).singleton() ==
            ArrayMarker &&
        Complete.Cells.readValues(Complete.countCell()).singleton() ==
            CountMarker) {
      const auto RemoveEmpty = [](const ProvenValueSet &Values,
                                  bool Array) -> std::optional<ProvenValueSet> {
        if (Values.unknown())
          return std::nullopt;
        std::optional<ProvenValueSet> Narrowed;
        for (auto Value : Values.values()) {
          if (Value.ValueKind == RegisterValue::Kind::Constant &&
              Value.Value == (Array ? firstAccountOffset() : 0))
            continue;
          if (!Array && Value.ValueKind == RegisterValue::Kind::UnsignedRange) {
            auto Range = *unsignedValueRange(Value);
            if (Range.Lower == 0) {
              if (Range.Upper == 0)
                continue;
              Value = unsignedRangeValue({1, Range.Upper});
            }
          }
          if (!Narrowed)
            Narrowed = Value;
          else
            Narrowed->join(Value);
        }
        return Narrowed && !Narrowed->unknown() ? Narrowed : std::nullopt;
      };
      for (unsigned R = 0; R < kRegisterCount; ++R) {
        const bool Array = Complete.ArrayRegisters & registerBit(R);
        const bool Count = Complete.CountRegisters & registerBit(R);
        if ((Array || Count) && State.Registers[R].unknown())
          continue;
        if (Array)
          if (auto Narrowed = RemoveEmpty(State.Registers[R], true))
            if (*Narrowed != State.Registers[R])
              State.Registers[R] = std::move(*Narrowed);
        if (Count)
          if (auto Narrowed = RemoveEmpty(State.Registers[R], false))
            if (*Narrowed != State.Registers[R])
              State.Registers[R] = std::move(*Narrowed);
      }
      State.CompletedPrefix->NonemptyOriginalCount = true;
      Complete.Cells.visitCells(
          [&](const RegisterValue &Address, const ProvenValueSet &Marker) {
            const auto Kind = Marker.singleton();
            const bool InitialIterator =
                Complete.Iterator && Complete.Iterator->AtStart;
            const bool Array =
                Kind == ArrayMarker ||
                Kind == RegisterValue{RegisterValue::Kind::Constant, 3, 0} ||
                (InitialIterator && !Complete.Iterator->CursorStored &&
                 Complete.iteratorCell() == memoryAddress(Address) &&
                 Kind == RegisterValue{RegisterValue::Kind::Constant, 5, 0});
            const bool Count =
                Kind == CountMarker ||
                Kind == RegisterValue{RegisterValue::Kind::Constant, 4, 0} ||
                (InitialIterator && !Complete.Iterator->RemainingStored &&
                 Complete.iteratorCell(8) == memoryAddress(Address) &&
                 Kind == RegisterValue{RegisterValue::Kind::Constant, 6, 0});
            if (!Array && !Count)
              return;
            const auto &Before = State.Scratch.Values.readValues(Address);
            if (auto Narrowed = RemoveEmpty(Before, Array))
              if (*Narrowed != Before)
                State.Scratch.Values.writeValues(Address, std::move(*Narrowed));
          });
    }
  }
  return true;
}

std::optional<size_t> knownBranchSuccessor(const MedInstruction *Last,
                                           const ContextState &State,
                                           bool AllowSignedRanges = false) {
  if (!Last || Last->Semantics.Terminator != TerminatorKind::ConditionalJump)
    return std::nullopt;
  const ProvenValueSet Immediate(RegisterValue{
      RegisterValue::Kind::Constant,
      normalizeImmediate(Last->Immediate, Last->Semantics.Immediate), 0});
  const ProvenValueSet Nonzero(unsignedRangeValue({1, UINT64_MAX}));
  const auto Values = [&](unsigned Register) -> const ProvenValueSet & {
    return State.Registers[Register].unknown() &&
                   (State.NonzeroRegisters & registerBit(Register))
               ? Nonzero
               : State.Registers[Register];
  };
  const auto &Right =
      Last->Semantics.Source == OperandSourceKind::SourceRegister
          ? Values(Last->Src)
          : Immediate;
  const auto Outcome = [&](const RegisterValue &Left,
                           const RegisterValue &RHS) -> std::optional<bool> {
    if (Left.ValueKind == RegisterValue::Kind::Constant &&
        RHS.ValueKind == RegisterValue::Kind::Constant)
      return evaluateBranchCondition(Last->Op, Last->Width, Left.Value,
                                     RHS.Value);
    bool SignedOrder = false;
    switch (Last->Op) {
    case Operation::Eq:
    case Operation::Ne:
    case Operation::UGt:
    case Operation::UGe:
    case Operation::ULt:
    case Operation::ULe:
      break;
    case Operation::SGt:
    case Operation::SGe:
    case Operation::SLt:
    case Operation::SLe:
      if (!AllowSignedRanges)
        return std::nullopt;
      SignedOrder = true;
      break;
    default:
      // A bit-test has no monotone interval ordering. Exact scalar transfer
      // above still handles it.
      return std::nullopt;
    }
    if (Last->Width == kDoubleWordBitWidth &&
        (Last->Op == Operation::Eq || Last->Op == Operation::Ne)) {
      const auto DisjointFrameLiteral = [&](const RegisterValue &Frame,
                                            const RegisterValue &Literal) {
        if (Frame.ValueKind != RegisterValue::Kind::StackAddress ||
            Frame.Value <= kRegisterCount ||
            Literal.ValueKind != RegisterValue::Kind::Constant)
          return false;
        const auto Limit = State.Scratch.Values.frameTranslationBound();
        // The concrete address is the nominal coordinate plus the current
        // depth translation. Unsigned distance also handles a wrapping range.
        return Limit && Literal.Value - *effectiveAddress(Frame, 0) > *Limit;
      };
      if (DisjointFrameLiteral(Left, RHS) || DisjointFrameLiteral(RHS, Left))
        return Last->Op == Operation::Ne;
      if (const auto Difference =
              State.Scratch.Values.capturedDifference(Left, RHS);
          Difference && Difference->Lower == 0 && Difference->Upper == 0)
        return evaluateBranchCondition(Last->Op, Last->Width, 0, 0);
    }
    if (Last->Width == kDoubleWordBitWidth &&
        Left.ValueKind == RegisterValue::Kind::SymbolicAddress &&
        RHS.ValueKind == RegisterValue::Kind::SymbolicAddress &&
        Left.Value == RHS.Value) {
      // Both operands name the same actual value. Equality is unchanged by
      // modular addition. Ordering also needs each translated bound to avoid
      // wrap; distinct capture names and signed/truncated comparisons cannot
      // inherit this relation.
      if (Last->Op == Operation::Eq || Last->Op == Operation::Ne)
        return evaluateBranchCondition(Last->Op, Last->Width,
                                       static_cast<uint64_t>(Left.Offset),
                                       static_cast<uint64_t>(RHS.Offset));
      const auto L = State.Scratch.Values.valueRange(Left);
      const auto R = State.Scratch.Values.valueRange(RHS);
      if (L && R)
        return evaluateBranchCondition(Last->Op, Last->Width, L->Lower,
                                       R->Lower);
    }
    auto L = State.Scratch.Values.valueRange(Left);
    auto R = State.Scratch.Values.valueRange(RHS);
    if (!L || !R || L->Lower > L->Upper || R->Lower > R->Upper)
      return std::nullopt;
    if (Last->Width == kWordBitWidth) {
      const auto Truncate = [](UnsignedValueRange Range) {
        if (Range.Lower >> kWordBitWidth != Range.Upper >> kWordBitWidth)
          return UnsignedValueRange{0, UINT32_MAX};
        return UnsignedValueRange{static_cast<uint32_t>(Range.Lower),
                                  static_cast<uint32_t>(Range.Upper)};
      };
      *L = Truncate(*L);
      *R = Truncate(*R);
    }
    if (SignedOrder) {
      if (Last->Width != kWordBitWidth && Last->Width != kDoubleWordBitWidth)
        return std::nullopt;
      const uint64_t SignBit = uint64_t{1} << (Last->Width - 1);
      // Signed ordering is monotone within each sign half. An unsigned
      // interval crossing the sign bit cannot use its endpoints as bounds.
      if (((L->Lower ^ L->Upper) & SignBit) ||
          ((R->Lower ^ R->Upper) & SignBit))
        return std::nullopt;
    }
    const bool Result =
        evaluateBranchCondition(Last->Op, Last->Width, L->Lower, R->Lower);
    if (Last->Op == Operation::Eq || Last->Op == Operation::Ne) {
      const bool Overlap = L->Lower <= R->Upper && R->Lower <= L->Upper;
      if (Overlap && (L->Lower != L->Upper || R->Lower != R->Upper))
        return std::nullopt;
      return Result;
    }
    // The accepted intervals are monotone in both operands. Keep a successor
    // only when every corner agrees, using the ISA scalar owner.
    for (uint64_t LV : {L->Lower, L->Upper})
      for (uint64_t RV : {R->Lower, R->Upper})
        if (evaluateBranchCondition(Last->Op, Last->Width, LV, RV) != Result)
          return std::nullopt;
    return Result;
  };
  std::optional<bool> Taken;
  for (const auto &Left : Values(Last->Dst).values())
    for (const auto &RHS : Right.values()) {
      const auto Value = Outcome(Left, RHS);
      if (!Value || (Taken && *Taken != *Value))
        return std::nullopt;
      Taken = *Value;
    }
  if (!Taken)
    return std::nullopt;
  return *Taken ? *Last->BranchTarget : Last->Slot + Last->SlotWidth;
}

bool guardedProductIsNonzero(const MedInstruction &Instruction,
                             const ContextState &State) {
  if (Instruction.Op != Operation::Mul ||
      Instruction.Width != kDoubleWordBitWidth ||
      !(State.NonzeroRegisters & registerBit(Instruction.Dst)))
    return false;
  const auto Factor =
      Instruction.Semantics.Source == OperandSourceKind::SourceRegister
          ? State.Registers[Instruction.Src].singleton()
          : RegisterValue{RegisterValue::Kind::Constant,
                          normalizeImmediate(Instruction.Immediate,
                                             Instruction.Semantics.Immediate),
                          0};
  if (Factor.ValueKind != RegisterValue::Kind::Constant || !Factor.Value)
    return false;
  if (Factor.Value == 1)
    return true;
  if (!State.Predicate || !State.Predicate->Taken ||
      State.Predicate->Comparison->Width != kDoubleWordBitWidth)
    return false;
  const auto &Predicate = *State.Predicate;
  const auto &Comparison = *Predicate.Comparison;
  const bool Left = Predicate.LeftAliases & registerBit(Instruction.Dst);
  const bool Right = Predicate.RightAliases & registerBit(Instruction.Dst);
  if (Left == Right)
    return false;
  ContextState Probe;
  if (Left &&
      Comparison.Semantics.Source == OperandSourceKind::SourceRegister) {
    const auto Other = State.Registers[Comparison.Src].singleton();
    if (Other.ValueKind != RegisterValue::Kind::Constant)
      return false;
    Probe.Registers[Comparison.Src] = Other;
  } else if (Right) {
    const auto Other = State.Registers[Comparison.Dst].singleton();
    if (Other.ValueKind != RegisterValue::Kind::Constant)
      return false;
    Probe.Registers[Comparison.Dst] = Other;
  }
  // Reuse the branch owner to exclude every overflowing operand. This probe
  // is temporary: only the resulting nonzero fact enters the CFG fixed point.
  Probe.Registers[Left ? Comparison.Dst : Comparison.Src] =
      unsignedRangeValue({UINT64_MAX / Factor.Value + 1, UINT64_MAX});
  const auto Selected = knownBranchSuccessor(&Comparison, Probe);
  return Selected &&
         (*Selected == *Comparison.BranchTarget) != *Predicate.Taken;
}

void pushAbstractFrame(std::array<ProvenValueSet, kRegisterCount> &State,
                       const SBFProgram &Program) {
  const auto Values = State[kFramePointerRegister].values();
  std::optional<ProvenValueSet> Frames;
  for (const auto &Value : Values) {
    RegisterState Registers{};
    Registers[kFramePointerRegister] = Value;
    pushAbstractFrame(Registers, Program);
    if (!Frames)
      Frames = Registers[kFramePointerRegister];
    else
      Frames->join(Registers[kFramePointerRegister]);
  }
  State[kFramePointerRegister] = Frames.value_or(ProvenValueSet{});
}

void pushAbstractFrame(ContextState &State, const SBFProgram &Program) {
  pushAbstractFrame(State.Registers, Program);
}

uint64_t stateBytes(const ContextState &State) {
  uint64_t Bytes = sizeof(State) + State.Scratch.retainedByteEstimate() +
                   State.OriginScratch.retainedByteEstimate() +
                   State.Postconditions.retainedByteEstimate() +
                   State.InputSpills.retainedByteEstimate() +
                   State.ValidatedAccountCountSpills.retainedByteEstimate() +
                   State.NonzeroSpills.retainedByteEstimate() +
                   State.InputWrites.Writes.capacity() * sizeof(MemoryWrite) +
                   State.DefinedCaptures.capacity() * sizeof(uint64_t);
  if (State.CheckedIndex)
    Bytes += sizeof(CheckedCountIndex) +
             State.CheckedIndex->CurrentSpills.retainedByteEstimate() +
             State.CheckedIndex->NextSpills.retainedByteEstimate() +
             State.CheckedIndex->EarlierSpills.retainedByteEstimate() +
             State.CheckedIndex->ArrayBaseSpills.retainedByteEstimate() +
             State.CheckedIndex->FreshFirstSpills.retainedByteEstimate() +
             State.CheckedIndex->InputPointerSpills.retainedByteEstimate();
  if (State.CompletedPrefix) {
    Bytes += State.CompletedPrefix->Cells.retainedByteEstimate();
    Bytes +=
        State.CompletedPrefix->NonemptyArrayBases.capacity() * sizeof(uint64_t);
    if (State.CompletedPrefix->Allocation)
      Bytes += State.CompletedPrefix->Allocation->Captures.capacity() *
               sizeof(uint64_t);
    Bytes += State.CompletedPrefix->SavedAllocations.capacity() *
             sizeof(CompletedArrayPrefix::SavedAllocation);
    Bytes += State.CompletedPrefix->AllocationOrders.capacity() *
             sizeof(CompletedArrayPrefix::AllocationOrder);
  }
  if (State.Tagged)
    Bytes += State.Tagged->retainedByteEstimate();
  if (State.Nullable)
    Bytes += State.Nullable->retainedByteEstimate();
  for (const auto &Value : State.Registers)
    Bytes += Value.allocatedBytes();
  for (const auto &Origin : State.Origins)
    Bytes += Origin.allocatedBytes();
  return Bytes;
}

// The caller establishes that Proof covers every input represented by Result.
// Keep memory and target evidence unchanged; one literal fits inline storage.
void refineLiteralReturn(ContextState &Result, const ContextState &Proof) {
  const auto Value = Proof.Registers[kReturnRegister].singleton();
  if (Value.ValueKind != RegisterValue::Kind::Constant ||
      !Result.Registers[kReturnRegister].unknown())
    return;
  Result.Registers[kReturnRegister] = Value;
  Result.Origins[kReturnRegister] = Value;
  Result.InputExpressions[kReturnRegister].reset();
}

std::optional<uint64_t> maximumCopyLength(const ProvenValueSet &Lengths) {
  if (Lengths.unknown())
    return std::nullopt;
  uint64_t Maximum = 0;
  for (const auto &Length : Lengths.values()) {
    if (Length.ValueKind != RegisterValue::Kind::Constant ||
        Length.Value > kMaxModeledScratchBytes)
      return std::nullopt;
    Maximum = std::max(Maximum, Length.Value);
  }
  return Maximum;
}

void profileInput(llvm::FoldingSetNodeID &ID, size_t Block, bool Generic,
                  const ContextState &Input) {
  ID.AddInteger(Block);
  ID.AddBoolean(Generic);
  ID.AddBoolean(Input.ValidatedInputBytesIntact);
  ID.AddBoolean(Input.ValidatedInputLayoutIntact);
  ID.AddBoolean(Input.ValidatedInputCountWordIntact);
  ID.AddBoolean(Input.CompletedPrefix.has_value());
  if (Input.CompletedPrefix) {
    const auto ProfileSource = [&](const RegisterValue &Source) {
      ID.AddInteger(static_cast<uint8_t>(Source.ValueKind));
      ID.AddInteger(Source.Value);
      ID.AddInteger(Source.Offset);
    };
    ProfileSource(Input.CompletedPrefix->ArraySource);
    ID.AddInteger(Input.CompletedPrefix->NonemptyArrayBases.size());
    for (uint64_t Capture : Input.CompletedPrefix->NonemptyArrayBases)
      ID.AddInteger(Capture);
    ID.AddInteger(Input.CompletedPrefix->ArrayRegisters);
    ID.AddInteger(Input.CompletedPrefix->CountRegisters);
    ID.AddInteger(Input.CompletedPrefix->NextRecordRegisters);
    ID.AddInteger(Input.CompletedPrefix->InitializedRecordRegisters);
    ID.AddBoolean(Input.CompletedPrefix->NonemptyOriginalCount);
    ID.AddInteger(Input.CompletedPrefix->BoxFields);
    ID.AddBoolean(Input.CompletedPrefix->KeyPointerFields);
    ID.AddInteger(Input.CompletedPrefix->BooleanFields);
    ID.AddBoolean(Input.CompletedPrefix->HeapBelowArray);
    ID.AddBoolean(Input.CompletedPrefix->HeapFence.has_value());
    if (Input.CompletedPrefix->HeapFence)
      ProfileSource(*Input.CompletedPrefix->HeapFence);
    ID.AddInteger(Input.CompletedPrefix->FirstBoxRegisters);
    ID.AddInteger(Input.CompletedPrefix->FirstBoxTailRegisters);
    ID.AddInteger(Input.CompletedPrefix->SecondBoxRegisters);
    ID.AddInteger(Input.CompletedPrefix->SecondBoxBorrowRegisters);
    ID.AddInteger(Input.CompletedPrefix->BoundedAllocationRegisters);
    ID.AddInteger(Input.CompletedPrefix->BoundedBelowSavedRegisters);
    ID.AddInteger(Input.CompletedPrefix->BoundedBelowSavedCapture);
    ID.AddBoolean(Input.CompletedPrefix->Allocation.has_value());
    if (Input.CompletedPrefix->Allocation) {
      ID.AddInteger(Input.CompletedPrefix->Allocation->Captures.size());
      for (const auto Capture : Input.CompletedPrefix->Allocation->Captures)
        ID.AddInteger(Capture);
      ID.AddInteger(Input.CompletedPrefix->Allocation->BaseOffset);
      ID.AddInteger(Input.CompletedPrefix->Allocation->MinimumBytes);
      ID.AddInteger(Input.CompletedPrefix->Allocation->RequestStride);
      ID.AddInteger(Input.CompletedPrefix->Allocation->RequestCarriers);
    }
    ID.AddInteger(Input.CompletedPrefix->SavedAllocations.size());
    for (const auto &Saved : Input.CompletedPrefix->SavedAllocations) {
      ID.AddInteger(Saved.Capture);
      ID.AddInteger(Saved.BaseOffset);
      ID.AddInteger(Saved.MinimumBytes);
    }
    ID.AddInteger(Input.CompletedPrefix->AllocationOrders.size());
    for (const auto &Fact : Input.CompletedPrefix->AllocationOrders) {
      ID.AddInteger(Fact.NewCapture);
      ID.AddInteger(Fact.NewBaseOffset);
      ID.AddInteger(Fact.EarlierCapture);
      ID.AddInteger(Fact.EarlierBaseOffset);
    }
    ID.AddBoolean(Input.CompletedPrefix->Iterator.has_value());
    if (const auto &Iterator = Input.CompletedPrefix->Iterator) {
      ID.AddInteger(Iterator->CursorOffset);
      ID.AddInteger(Iterator->CursorRegisters);
      ID.AddInteger(Iterator->RemainingRegisters);
      ID.AddInteger(Iterator->AdvancedCursorRegisters);
      ID.AddInteger(Iterator->DecrementedRemainingRegisters);
      ID.AddInteger(Iterator->CurrentRecordRegisters);
      ID.AddInteger(Iterator->PreviousRecordRegisters);
      ID.AddInteger(Iterator->PreviousRemainingRegisters);
      ID.AddBoolean(Iterator->Nonempty);
      ID.AddBoolean(Iterator->CursorStored);
      ID.AddBoolean(Iterator->RemainingStored);
      ID.AddBoolean(Iterator->AtStart);
      ID.AddBoolean(Iterator->CanSkipNext);
    }
    Input.CompletedPrefix->Cells.profile(ID);
  }
  for (const auto &Value : Input.Registers)
    Value.profile(ID);
  Input.Scratch.Memory.profile(ID);
  Input.Scratch.Values.profile(ID);
}

struct ContextCall : CallXSummaryEdge {
  bool ReadProjectedInput = false;
  std::vector<CallXContextEvidence> InputExpressionTargets;
};

struct FunctionContext : llvm::FoldingSetNode {
  bool HasMemoryTransfer = false;
  bool HasInlineStores = false;
  size_t ID;
  size_t EntryBlock;
  ContextState Input;
  std::optional<ContextState> Return;
  // A completed summary writes a related array pointer and count at +16/+24
  // of this return object on every returning path.
  std::optional<RegisterValue> CompletedArrayOutput;
  std::optional<TaggedMemory> TaggedReturn;
  std::vector<CallXContextEvidence> Sites;
  std::vector<ContextCall> Calls;
  bool IsRoot = false;
  bool Published = false;
  bool Generic;
  bool Complete = false;
  bool PreservesMemory = true;
  bool WritesOnlyOwnAndChildFrames = true;
  // CPI account writes have no ordinary syscall write window. Propagate that
  // possible input mutation separately from the ordinary mod/ref windows.
  bool MayHaveUnwindowedInputWrite = false;
  // The symbolic lane can express an argument using its relation to the entry
  // frame even when the body never reads r10. Preserve that anchor on reuse.
  uint16_t ReuseInputRegisters = registerBit(kFramePointerRegister);
  // Keep exploring the original register inputs while variant space remains.
  // At capacity, reads confined to nonreturning, unproven subtrees cannot
  // guard the returning value or the target evidence already retained.
  uint16_t ObservableInputRegisters = registerBit(kFramePointerRegister);
  // The generic node outlives replaceable forwarding variants, so eviction
  // cannot repeatedly rediscover the same exploratory image binding.
  uint16_t ExploredImageRegisters = 0;
  uint16_t ExploredCapturedRegisters = 0;
  uint16_t ExploredFrameRegisters = 0;
  bool ReuseReadsMemory = false;
  bool HasTargetEvidence = false;
  MemoryEffects Effects;
  MemoryEffects ReadEffects;
  size_t RootGeneration = 0;
  size_t IncomingReferences = 0;
  uint64_t RetainedBytes = 0;

  FunctionContext(size_t ID, size_t EntryBlock, const ContextState &Input,
                  bool Generic)
      : ID(ID), EntryBlock(EntryBlock), Input(Input), Generic(Generic) {}

  void Profile(llvm::FoldingSetNodeID &ID) const {
    profileInput(ID, EntryBlock, Generic, Input);
  }

  bool isUnreferencedSolverNode() const {
    return !Generic && Complete && !IsRoot && !Published &&
           IncomingReferences == 0;
  }
};

struct BlockState {
  ContextState Entry;
  bool Queued = false;
  uint16_t DefinitelyWritten = 0;
};

struct RecursionRetry {
  FunctionContext *Summary;
  size_t CalleeEntry;
};

class ContextFlow {
public:
  ContextFlow(const SBFProgram &Program, const CallXContextOptions &Options)
      : Program(Program), Options(Options), Index(Program.Med),
        Offsets(Program.Med.Blocks.size() + 1) {
    for (const MedBlock &Block : Program.Med.Blocks)
      ByEntry.emplace(Block.StartSlot, Block.ID);
    for (const CFGEdge &Edge : Program.Low.Edges)
      if (Edge.To && getEdgeKindInfo(Edge.Kind).IsIntraprocedural)
        ++Offsets[Edge.From + 1];
    std::partial_sum(Offsets.begin(), Offsets.end(), Offsets.begin());
    Successors.resize(Offsets.back());
    auto Next = Offsets;
    for (const CFGEdge &Edge : Program.Low.Edges)
      if (Edge.To && getEdgeKindInfo(Edge.Kind).IsIntraprocedural)
        Successors[Next[Edge.From]++] = *Edge.To;
    PredecessorCounts.resize(Program.Med.Blocks.size());
    for (size_t Next : Successors)
      PredecessorCounts[Next] =
          std::min<unsigned>(2, PredecessorCounts[Next] + 1);
    std::vector<bool> Seen(Program.Med.Blocks.size());
    std::vector<std::pair<size_t, size_t>> DFS;
    std::vector<size_t> Postorder;
    for (size_t Root = 0; Root < Seen.size(); ++Root) {
      if (Seen[Root])
        continue;
      Seen[Root] = true;
      DFS.emplace_back(Root, Offsets[Root]);
      while (!DFS.empty()) {
        auto &[Block, Edge] = DFS.back();
        if (Edge == Offsets[Block + 1]) {
          Postorder.push_back(Block);
          DFS.pop_back();
          continue;
        }
        const size_t Child = Successors[Edge++];
        if (!Seen[Child]) {
          Seen[Child] = true;
          DFS.emplace_back(Child, Offsets[Child]);
        }
      }
    }
    BlockOrder.resize(Seen.size());
    for (size_t I = 0; I < Postorder.size(); ++I)
      BlockOrder[Postorder[I]] = Postorder.size() - I - 1;
  }

  llvm::Expected<CallXContextReport> run();

private:
  using CaptureBinding =
      llvm::function_ref<llvm::Expected<RegisterValue>(RegisterValue)>;

  llvm::Expected<FunctionContext *>
  summarize(size_t Entry, const ContextState &Input, bool Generic = false,
            CallXInputGeneralization *Generalization = nullptr,
            bool *ReadProjectedInput = nullptr);
  llvm::Expected<bool> memoryInputsMatch(const FunctionContext &Candidate,
                                         const ContextState &Input,
                                         bool &CoveringInputs);
  llvm::Error computeInputDependencies();
  llvm::Error computeReturnReachability();
  llvm::Error widenCapturedState(ContextState &State, size_t Owner,
                                 size_t NextOrder);
  uint16_t usedCalleeInputs(const MedInstruction &Call, size_t Entry,
                            uint16_t Inputs) const {
    // EXIT alone observes only its scalar result. If the caller discards
    // that result, incoming r0 cannot affect the continuation or memory.
    if (!LiveCallReturns[Call.Slot] &&
        Index.find(Program.Med.Blocks[Entry].StartSlot)->Op == Operation::Exit)
      return Inputs & ~registerBit(kReturnRegister);
    return Inputs;
  }
  llvm::Error refineLoadedEquality(const MedBlock &Block, size_t Successor,
                                   ContextState &State);
  llvm::Expected<std::array<std::optional<RegisterValue>, kRegisterCount>>
  unchangedLoadedCells(const MedBlock &Block, uint16_t Registers,
                       const ContextState &State);
  llvm::Expected<std::optional<size_t>>
  restoredEntryWord(const MedInstruction &Store, const MedBlock &Block,
                    const ContextState &State);
  ContextState genericInput() const;
  llvm::Expected<RegisterValue> captureAddress(size_t Owner, size_t Slot,
                                               uint64_t Source,
                                               UnsignedValueRange Bounds);
  llvm::Error captureStoredReturn(const FunctionContext &Owner,
                                  const MedInstruction &Instruction,
                                  ContextState &State,
                                  CaptureBinding Bind = nullptr);
  llvm::Error bindCheckedBoxFields(const FunctionContext &Owner,
                                   const MedInstruction &Instruction,
                                   ContextState &State);
  llvm::Error transferCaptured(const FunctionContext &Owner,
                               const MedInstruction &Instruction,
                               ContextState &State, MissingRegisters *Missing,
                               CaptureBinding Bind = nullptr);
  llvm::Error collectEntryPrefixes(CallXContextReport &Report);
  void reclaimContext(FunctionContext &Context,
                      std::vector<size_t> *Unreferenced = nullptr,
                      bool ReleasePublishedChildren = false);
  void publishRoot(FunctionContext &Context);
  void reclaimOrphanedContexts(size_t Entry);
  std::optional<RecursionRetry>
  unblockedRecursiveCall(FunctionContext &Context) const;
  bool hasCompletedObjectResult(const FunctionContext &Context) const;
  llvm::Expected<std::optional<CallXCompletedResultBinding>>
  completedObjectBinding(const FunctionContext &Original,
                         const FunctionContext &Replacement);
  llvm::Expected<bool>
  generalizeRedundantContext(size_t Entry, const ContextState &Input,
                             std::optional<RecursionRetry> Retry = std::nullopt,
                             bool RootRequest = false);
  llvm::Expected<bool> replay(FunctionContext &Context, size_t BlockID,
                              ContextState &State, uint16_t &Defined,
                              bool Collect);
  llvm::Expected<bool> call(FunctionContext &Context,
                            const MedInstruction &Instruction,
                            ContextState &State, bool Collect);
  struct MemoryPathInstantiation {
    ContextState Output;
    MemoryEffects Effects;
    MemoryEffects Reads;
    std::optional<size_t> CopySlot;
    uint64_t CopySize = 0;
    bool MayCopy = false;
    size_t Instructions = 0;
    size_t Stores = 0;
  };
  llvm::Expected<bool>
  foldGuestCopyIterations(size_t EntrySlot, const MedBlock &Block,
                          RegisterValue Length, ContextState &State,
                          MemoryPathInstantiation &Result,
                          llvm::function_ref<llvm::Error()> RetainState);
  struct CachedMemoryPath {
    size_t Entry;
    size_t BindSlot;
    bool FixedMemory;
    bool PreserveOlderCallerCells;
    std::optional<RegisterValue> WatchedTag;
    unsigned WatchedTagWidth;
    ContextState Input;
    MemoryPathInstantiation Result;
    uint64_t ChargedBytes;
  };
  llvm::Expected<std::optional<MemoryPathInstantiation>> instantiateMemoryPath(
      const FunctionContext &Owner, size_t Entry, const ContextState &Input,
      bool FixedMemory, CaptureBinding Bind, size_t BindSlot,
      std::optional<RegisterValue> WatchedTag = std::nullopt,
      unsigned WatchedTagWidth = 1, bool PreserveOlderCallerCells = false);
  std::optional<RegisterValue> immediatePostCallTag(const MedInstruction &Call,
                                                    const ContextState &State,
                                                    bool AllowWord,
                                                    unsigned &TagWidth) const;
  llvm::Expected<bool> callTarget(FunctionContext &Context,
                                  const MedInstruction &Instruction,
                                  ContextState &State, bool Collect);
  bool hasRegisteredLegacyRuntime(const MedInstruction &Instruction) const {
    return Instruction.Dispatch ==
               CallDispatchPolicy::LegacyRuntimeThenFunction &&
           Program.isSyscallRegistered(
               static_cast<uint32_t>(Instruction.Immediate));
  }
  // A folded CALLX target can depend on the incoming MedIR register
  // facts. A proof quantified over all invocation inputs uses direct calls.
  std::optional<size_t> directGuestCallee(const MedInstruction &I) const {
    if (I.Op != Operation::Call || I.Call != CallKind::Internal ||
        !I.CallTarget || hasRegisteredLegacyRuntime(I))
      return std::nullopt;
    auto It = ByEntry.find(*I.CallTarget);
    if (It == ByEntry.end() || !Index.find(*I.CallTarget))
      return std::nullopt;
    return It->second;
  }
  std::optional<size_t> rawTargetSlot(va_t Address) const {
    return rawCallXTargetSlot(Address, Program.Low.TextAddress,
                              Program.Low.Instructions.size());
  }
  bool checkedHeapBumpAllocator(size_t Entry) {
    const auto [It, Inserted] = CheckedHeapBumpAllocators.try_emplace(Entry);
    if (Inserted)
      It->second = isCheckedHeapBumpAllocator(Program, Entry);
    return It->second;
  }
  bool boundedGuestMemcpy(size_t Entry) {
    const auto [It, Inserted] = BoundedGuestMemcpys.try_emplace(Entry);
    if (Inserted)
      It->second = isBoundedGuestMemcpy(Program, Entry);
    return It->second;
  }
  void transfer(const MedInstruction &Instruction, ContextState &State,
                MissingRegisters *Missing, bool PairwiseRanges = false);
  void transferValues(const MedInstruction &Instruction, ContextState &State,
                      bool PairwiseRanges = false,
                      const CompletedArrayPrefix *CopyCertificate = nullptr);
  void transferTaggedMemory(const MedInstruction &Instruction,
                            ContextState &State);
  llvm::Expected<bool>
  refineTaggedBranch(const FunctionContext &Context, const MedBlock &Block,
                     size_t Successor, ContextState &State,
                     std::optional<RegisterValue> WatchedTag = std::nullopt,
                     unsigned WatchedWidth = 0);
  llvm::Expected<std::optional<std::pair<RegisterValue, unsigned>>>
  forwardedTagLoad(size_t Successor, const ContextState &State,
                   llvm::ArrayRef<std::pair<RegisterValue, unsigned>> Loads,
                   const RegisterValue &Tag, unsigned Width);
  void refineOrigins(const FunctionContext &Context, ContextState &State);
  llvm::Expected<size_t> inputExpression(CallXInputExpression Expression);
  llvm::Expected<std::optional<size_t>>
  inputUnionExpression(llvm::ArrayRef<size_t> Alternatives);
  llvm::Error joinStates(ContextState &State, const ContextState &Other);
  llvm::Error joinCapturedStates(const FunctionContext &Owner, size_t Block,
                                 ContextState &State,
                                 const ContextState &Other);
  bool needsSummaryInputGuards(const FunctionContext &Summary,
                               const ContextCall &Edge) const {
    // A structurally nonreturning subtree cannot affect caller returns. Its
    // inputs still guard any target evidence retained there or on this edge.
    // Reusing an unknown target cannot invent a proof for different inputs.
    return MayReturnFromBlock[Summary.EntryBlock] ||
           Summary.HasTargetEvidence || !Edge.InputExpressionTargets.empty();
  }
  llvm::Expected<std::optional<size_t>> inputMemoryGuard(MemoryEffects Effects);
  void addMemoryReadEffects(MemoryEffects &Effects,
                            const MedInstruction &Instruction,
                            const ContextState &State) const;
  void addMemoryAccessEffects(MemoryEffects &Effects,
                              const MedInstruction &Instruction,
                              const ContextState &State,
                              unsigned AddressRegister) const;
  llvm::Expected<std::optional<size_t>>
  inputOriginExpression(const ProvenValueSet &Origins);
  llvm::Expected<std::optional<size_t>> composeReturnExpression(
      size_t Expression, const ContextState &State,
      const std::array<ProvenValueSet, kRegisterCount> &OriginEntry);
  llvm::Error transferInputExpression(const MedInstruction &Instruction,
                                      ContextState &State);
  bool inputExpressionBound(size_t Root, const ContextState &Input) const;
  uint64_t inputEvaluationBytes(size_t Root) const;
  llvm::Expected<ProvenValueSet>
  evaluateInputExpression(size_t Root, const ContextState &Input,
                          const ScratchState &EntryMemory,
                          std::vector<CallXInputExpressionValue> &Proof);
  llvm::Expected<size_t>
  applyStoredExpressions(const MemoryPostconditions &Postconditions,
                         const ContextState &Input,
                         const ScratchState &EntryMemory, ScratchState &Output);
  llvm::Error composeStoredExpressions(
      const MemoryPostconditions &Fields, const ContextState &State,
      const std::array<ProvenValueSet, kRegisterCount> &OriginEntry,
      std::vector<std::pair<RegisterValue, size_t>> &Composed);
  llvm::Error instantiateTargetInputs(FunctionContext &Caller,
                                      const FunctionContext &Callee,
                                      const ContextState &Input,
                                      ContextCall &Edge);
  ProvenValueSet loadTypedValue(const MedInstruction &Instruction,
                                const ProvenValueSet &Bases,
                                const StoredRegisterMemory &Memory) const;
  ProvenValueSet loadOrigin(const MedInstruction &Instruction,
                            const ContextState &State) const;
  void classifyTarget(CallXContextEvidence &Evidence,
                      const ProvenValueSet &Values,
                      const CallXMissingFact &Missing) const;
  CallXContextEvidence evidence(const FunctionContext &Context,
                                const MedInstruction &Instruction,
                                const ContextState &State,
                                const MissingRegisters &Missing,
                                bool BeyondEntry) const;
  llvm::Error retain(uint64_t Bytes) {
    if (Bytes > kCallXContextRetainedByteBudget - RetainedBytes) {
      for (const auto &Entry : CompletedMemoryPaths)
        RetainedBytes -= Entry.second.ChargedBytes;
      CompletedMemoryPaths.clear();
    }
    if (Bytes > kCallXContextRetainedByteBudget - RetainedBytes) {
      SpecializationBudgetExhausted = true;
      return llvm::make_error<llvm::StringError>(
          kCallXContextMemoryBudgetDiagnostic, llvm::inconvertibleErrorCode());
    }
    RetainedBytes += Bytes;
    PeakRetainedBytes = std::max(PeakRetainedBytes, RetainedBytes);
    return llvm::Error::success();
  }
  llvm::Error visit() {
    if (Visits == kCallXContextInstructionVisitBudget) {
      SpecializationBudgetExhausted = true;
      return llvm::make_error<llvm::StringError>(
          kCallXContextWorkBudgetDiagnostic, llvm::inconvertibleErrorCode());
    }
    ++Visits;
    return llvm::Error::success();
  }

  const SBFProgram &Program;
  const CallXContextOptions &Options;
  std::shared_ptr<SymbolicAddressSpace> CapturedAddresses =
      std::make_shared<SymbolicAddressSpace>();
  std::shared_ptr<const StoredMemoryCoordinates> Coordinates =
      std::make_shared<StoredMemoryCoordinates>(StoredMemoryCoordinates{
          frameTranslationLimit(Program.Low.TheVersion, Program.Config),
          CapturedAddresses});
  std::vector<CaptureDefinition> CaptureDefinitions;
  std::map<std::tuple<size_t, size_t, uint64_t, uint64_t, uint64_t>, size_t>
      CaptureIndex;
  // A join identity is scoped to one owner/block and its complete source set.
  // Flattening members makes repeated predecessor visits reuse the same name.
  std::map<std::tuple<size_t, size_t, std::vector<uint64_t>>, size_t>
      JoinedCaptureIndex;
  std::map<uint64_t, std::vector<uint64_t>> JoinedCaptureMembers;
  MedInstructionIndex Index;
  std::map<size_t, size_t> ByEntry;
  // A wrapper is scanned at most once even when many specialized callers
  // revisit the same allocator during fixed-point solving.
  std::map<size_t, bool> CheckedHeapBumpAllocators;
  std::map<size_t, bool> BoundedGuestMemcpys;
  // A caller-bound transfer can join scalar tails only when every local CFG
  // edge is forward. Counted-copy loops keep their progressing path solver.
  std::map<size_t, bool> ForwardOnlyMemoryPaths;
  std::vector<size_t> Offsets;
  std::vector<size_t> Successors;
  std::vector<size_t> BlockOrder;
  std::vector<uint8_t> PredecessorCounts;
  llvm::FoldingSet<FunctionContext> Cache;
  std::vector<std::unique_ptr<FunctionContext>> Contexts;
  std::set<size_t> ActiveEntries;
  std::map<size_t, FunctionContext *> GenericContexts;
  // Live variants in creation order. Stable context IDs outlive reclaimed
  // nodes; scanning that history for each replacement becomes quadratic.
  std::map<size_t, llvm::SmallVector<FunctionContext *,
                                     kCallXContextSpecializationsPerEntry>>
      Specializations;
  std::vector<uint16_t> InputRegisters;
  std::vector<uint16_t> ReturnCarriers;
  std::vector<bool> StoredReturnValues;
  std::vector<bool> LiveCallReturns;
  std::vector<bool> ReadsMemory;
  std::vector<bool> ContainsCalls;
  std::vector<bool> ReachesCallX;
  size_t ProjectedRegisters = 0;
  size_t ProjectedScratchSnapshots = 0;
  size_t DependencyVisits = 0;
  size_t CacheEvictions = 0;
  size_t GeneralizedPublishedSummaries = 0;
  size_t UnblockedRecursionRetries = 0;
  std::set<std::pair<size_t, size_t>> RetriedUnblockedCalls;
  size_t EquivalentGenericReuses = 0;
  size_t EquivalentSpecializedReuses = 0;
  size_t CoveringSpecializedReuses = 0;
  size_t SkippedNonCallXRoots = 0;
  size_t SkippedConstantBranchSuccessors = 0;
  size_t CanonicalizedFrameInputs = 0;
  size_t RootGeneration = 0;
  using ExpressionKey =
      std::tuple<CallXInputExpressionKind, size_t, uint64_t, int64_t, Opcode,
                 std::vector<size_t>, std::optional<size_t>>;
  std::map<ExpressionKey, size_t> ExpressionIndex;
  std::vector<CallXInputExpression> InputExpressions;
  std::vector<uint16_t> InputExpressionRegisters;
  std::vector<uint8_t> InputExpressionPaths;
  using MemoryGuardKey =
      std::tuple<bool, bool,
                 std::vector<std::tuple<RegisterValue::Kind, uint64_t, int64_t,
                                        uint64_t>>>;
  std::map<MemoryGuardKey, size_t> MemoryGuardIndex;
  std::vector<MemoryEffects> InputMemoryGuards;
  size_t InstantiatedTargetInputExpressions = 0;
  size_t InstantiatedStoredValueInputExpressions = 0;
  size_t InstantiatedReturnInputExpressions = 0;
  std::vector<uint8_t> MayReturnFromBlock;
  size_t ReturnReachabilityVisits = 0;
  bool SpecializationBudgetExhausted = false;
  size_t CheckedReplayInstructionVisits = 0;
  size_t DeferredCheckedReplays = 0;
  size_t Visits = 0;
  size_t CacheHits = 0;
  std::multimap<std::pair<size_t, unsigned>, CachedMemoryPath>
      CompletedMemoryPaths;
  uint64_t RetainedBytes = 0;
  uint64_t PeakRetainedBytes = 0;
};

llvm::Error ContextFlow::computeReturnReachability() {
  // Least fixed point of matched guest returns. A call requires its callee
  // AND continuation to return; a branch needs any successor. Host and unknown
  // indirect calls may return. Under the explicit host-runtime contract,
  // catalogued Never syscalls have no returning continuation. A mandatory
  // recursion cycle cannot bootstrap itself from an EXIT after it.
  const size_t Count = Program.Med.Blocks.size();
  const size_t Before = Visits;
  uint64_t TemporaryBytes =
      Count * (4 * sizeof(size_t) + sizeof(uint8_t)) + 2 * sizeof(size_t);
  if (auto Error = retain(Count * sizeof(uint8_t) + TemporaryBytes))
    return Error;
  const auto Release =
      llvm::scope_exit([&] { RetainedBytes -= TemporaryBytes; });
  MayReturnFromBlock.assign(Count, false);
  std::vector<uint8_t> TailReturns(Count);
  std::vector<size_t> RemainingCalls(Count), ReverseOffsets(Count + 1);
  for (const auto &Block : Program.Med.Blocks) {
    if (auto Error = visit())
      return Error;
    const auto *Last = Index.find(Block.EndSlot - 1);
    TailReturns[Block.ID] = Last && Last->Op == Operation::Exit;
    for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
      const auto *Instruction = Index.find(Slot);
      if (!Instruction)
        continue;
      if (auto Error = visit())
        return Error;
      if (const auto Entry = directGuestCallee(*Instruction)) {
        ++RemainingCalls[Block.ID];
        ++ReverseOffsets[*Entry + 1];
      } else if (Options.AssumeNeverReturningSyscalls &&
                 Instruction->Call == CallKind::Syscall &&
                 Instruction->Syscall &&
                 Instruction->Syscall->ReturnKind == SyscallReturnKind::Never) {
        // This unsatisfiable dependency has no reverse edge.
        ++RemainingCalls[Block.ID];
      }
    }
    for (size_t E = Offsets[Block.ID]; E < Offsets[Block.ID + 1]; ++E) {
      if (auto Error = visit())
        return Error;
      ++ReverseOffsets[Successors[E] + 1];
    }
  }
  std::partial_sum(ReverseOffsets.begin(), ReverseOffsets.end(),
                   ReverseOffsets.begin());
  struct Dependency {
    size_t Block;
    bool Callee;
  };
  const uint64_t EdgeBytes = ReverseOffsets.back() * sizeof(Dependency);
  if (auto Error = retain(EdgeBytes))
    return Error;
  TemporaryBytes += EdgeBytes;
  std::vector<Dependency> Reverse(ReverseOffsets.back());
  auto Next = ReverseOffsets;
  for (const auto &Block : Program.Med.Blocks) {
    for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
      const auto *Instruction = Index.find(Slot);
      if (!Instruction)
        continue;
      if (auto Error = visit())
        return Error;
      if (const auto Entry = directGuestCallee(*Instruction))
        Reverse[Next[*Entry]++] = {Block.ID, true};
    }
    for (size_t E = Offsets[Block.ID]; E < Offsets[Block.ID + 1]; ++E) {
      if (auto Error = visit())
        return Error;
      Reverse[Next[Successors[E]]++] = {Block.ID, false};
    }
  }
  std::vector<size_t> Pending;
  Pending.reserve(Count);
  const auto Admit = [&](size_t Block) {
    if (!MayReturnFromBlock[Block] && TailReturns[Block] &&
        RemainingCalls[Block] == 0) {
      MayReturnFromBlock[Block] = true;
      Pending.push_back(Block);
    }
  };
  for (size_t Block = 0; Block < Count; ++Block) {
    if (auto Error = visit())
      return Error;
    Admit(Block);
  }
  for (size_t I = 0; I < Pending.size(); ++I) {
    const size_t Block = Pending[I];
    for (size_t E = ReverseOffsets[Block]; E < ReverseOffsets[Block + 1]; ++E) {
      if (auto Error = visit())
        return Error;
      const auto &Use = Reverse[E];
      if (Use.Callee)
        --RemainingCalls[Use.Block];
      else
        TailReturns[Use.Block] = true;
      Admit(Use.Block);
    }
  }
  ReturnReachabilityVisits = Visits - Before;
  return llvm::Error::success();
}

void ContextFlow::reclaimContext(FunctionContext &Context,
                                 std::vector<size_t> *Unreferenced,
                                 bool ReleasePublishedChildren) {
  Cache.RemoveNode(&Context);
  for (const auto &Edge : Context.Calls)
    if (Edge.CalleeSummaryID) {
      auto &Child = *Contexts[*Edge.CalleeSummaryID];
      --Child.IncomingReferences;
      if (ReleasePublishedChildren && Child.IncomingReferences == 0 &&
          !Child.Generic && !Child.IsRoot && Child.Complete &&
          Child.RootGeneration < RootGeneration &&
          !ActiveEntries.contains(
              Program.Med.Blocks[Child.EntryBlock].StartSlot))
        Child.Published = false;
      if (Unreferenced && Child.isUnreferencedSolverNode())
        Unreferenced->push_back(Child.ID);
    }
  RetainedBytes -= Context.RetainedBytes;
  auto &Variants = Specializations.at(Context.EntryBlock);
  Variants.erase(std::find(Variants.begin(), Variants.end(), &Context));
  Contexts[Context.ID].reset();
  ++CacheEvictions;
}

void ContextFlow::publishRoot(FunctionContext &Context) {
  Context.IsRoot = true;
  // Generic calls initially discard locally known argument bindings. A
  // completed root with the same entry facts can prove a literal return for
  // every caller. Refine only that scalar result; the generic memory effects
  // and target evidence remain conservative. One constant fits the existing
  // inline register/origin value storage.
  if (!Context.Generic && Context.Return) {
    auto &Generic = *GenericContexts.at(Context.EntryBlock);
    if (Generic.Return &&
        Context.Input.ValidatedInputBytesIntact ==
            Generic.Input.ValidatedInputBytesIntact &&
        Context.Input.ValidatedInputLayoutIntact ==
            Generic.Input.ValidatedInputLayoutIntact &&
        Context.Input.ValidatedInputCountWordIntact ==
            Generic.Input.ValidatedInputCountWordIntact &&
        Context.Input.Registers == Generic.Input.Registers &&
        Context.Input.Scratch == Generic.Input.Scratch)
      refineLiteralReturn(*Generic.Return, *Context.Return);
  }
  if (Context.Published)
    return;
  std::vector<size_t> Pending;
  Pending.reserve(Contexts.size());
  Context.Published = true;
  Pending.push_back(Context.ID);
  for (size_t I = 0; I < Pending.size(); ++I)
    for (const auto &Edge : Contexts[Pending[I]]->Calls)
      if (Edge.CalleeSummaryID) {
        auto &Child = *Contexts[*Edge.CalleeSummaryID];
        if (!Child.Published) {
          Child.Published = true;
          Pending.push_back(Child.ID);
        }
      }
}

void ContextFlow::reclaimOrphanedContexts(size_t Entry) {
  // Avoid discarding reusable inputs when the four variants are all pinned.
  const auto CouldReleaseEntry = [&](const auto &Context) {
    return Context && Context->EntryBlock == Entry && !Context->Generic &&
           !Context->Published && Context->Complete &&
           Context->RootGeneration < RootGeneration &&
           !ActiveEntries.contains(Program.Med.Blocks[Entry].StartSlot);
  };
  const auto &Variants = Specializations.at(Entry);
  if (std::none_of(Variants.begin(), Variants.end(), CouldReleaseEntry))
    return;

  std::vector<bool> Live(Contexts.size());
  std::vector<size_t> Pending;
  Pending.reserve(Contexts.size());
  for (const auto &Context : Contexts) {
    if (!Context)
      continue;
    Live[Context->ID] = Context->Published;
    if (!Context->Published &&
        (Context->Generic || !Context->Complete ||
         Context->RootGeneration == RootGeneration ||
         ActiveEntries.contains(
             Program.Med.Blocks[Context->EntryBlock].StartSlot))) {
      Live[Context->ID] = true;
      Pending.push_back(Context->ID);
    }
  }
  for (size_t I = 0; I < Pending.size(); ++I)
    for (const auto &Edge : Contexts[Pending[I]]->Calls)
      if (Edge.CalleeSummaryID && !Live[*Edge.CalleeSummaryID]) {
        Live[*Edge.CalleeSummaryID] = true;
        Pending.push_back(*Edge.CalleeSummaryID);
      }
  if (std::none_of(Variants.begin(), Variants.end(), [&](const auto &Context) {
        return CouldReleaseEntry(Context) && !Live[Context->ID];
      }))
    return;

  // Release old orphan parents and their newly unreferenced children only
  // when that can supply a variant. Current-root and published graphs stay
  // live.
  Pending.clear();
  for (const auto &Context : Contexts)
    if (Context && !Live[Context->ID] && Context->isUnreferencedSolverNode())
      Pending.push_back(Context->ID);
  for (size_t I = 0; I < Pending.size(); ++I)
    if (!Live[Pending[I]])
      reclaimContext(*Contexts[Pending[I]], &Pending);
}

std::optional<RecursionRetry>
ContextFlow::unblockedRecursiveCall(FunctionContext &Context) const {
  const size_t OwnEntry = Program.Med.Blocks[Context.EntryBlock].StartSlot;
  for (const auto &Call : Context.Calls)
    if (Call.Barrier == CallXSummaryBarrier::RecursiveCall &&
        Call.CalleeEntrySlot && *Call.CalleeEntrySlot != OwnEntry &&
        !ActiveEntries.contains(*Call.CalleeEntrySlot) &&
        !RetriedUnblockedCalls.contains(
            {Context.EntryBlock, *Call.CalleeEntrySlot}))
      return RecursionRetry{&Context, *Call.CalleeEntrySlot};
  return std::nullopt;
}

bool ContextFlow::hasCompletedObjectResult(
    const FunctionContext &Context) const {
  if (!Context.Complete || !Context.Return || Context.TaggedReturn ||
      !Context.Effects.Unknown || !Context.Return->Scratch.Memory.empty() ||
      Context.Return->Postconditions.copyCount() ||
      Context.Return->Postconditions.expressionCount() ||
      Context.Return->InputExpressions[kReturnRegister])
    return false;
  const auto Object = Context.Return->Registers[kReturnRegister].singleton();
  return Object.ValueKind == RegisterValue::Kind::SymbolicAddress &&
         CaptureDefinitions[Object.Value].Owner == Context.ID &&
         Context.Return->Origins[kReturnRegister] ==
             Context.Return->Registers[kReturnRegister];
}

llvm::Expected<std::optional<CallXCompletedResultBinding>>
ContextFlow::completedObjectBinding(const FunctionContext &Original,
                                    const FunctionContext &Replacement) {
  const auto NoBinding = std::optional<CallXCompletedResultBinding>{};
  if (Original.Input.ValidatedInputBytesIntact !=
          Replacement.Input.ValidatedInputBytesIntact ||
      Original.Input.ValidatedInputLayoutIntact !=
          Replacement.Input.ValidatedInputLayoutIntact ||
      Original.Input.ValidatedInputCountWordIntact !=
          Replacement.Input.ValidatedInputCountWordIntact ||
      Original.Input.CompletedPrefix != Replacement.Input.CompletedPrefix ||
      !hasCompletedObjectResult(Replacement))
    return NoBinding;
  // The old calls have both completed. Compare their actual results under a
  // single changed frame argument, not a guessed dependency of a new input.
  std::optional<int64_t> Delta;
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    if (Original.Input.Registers[R] == Replacement.Input.Registers[R])
      continue;
    const auto A = Original.Input.Registers[R].singleton();
    const auto B = Replacement.Input.Registers[R].singleton();
    int64_t Offset;
    if (Delta || R == kFramePointerRegister ||
        A.ValueKind != RegisterValue::Kind::StackAddress ||
        B.ValueKind != RegisterValue::Kind::StackAddress ||
        A.Value != B.Value || llvm::SubOverflow(A.Offset, B.Offset, Offset))
      return NoBinding;
    Delta = Offset;
  }
  if (!Delta)
    return NoBinding;
  const auto A = Original.Return->Registers[kReturnRegister].singleton();
  const auto B = Replacement.Return->Registers[kReturnRegister].singleton();
  if (A.Offset != B.Offset)
    return NoBinding;
  // Equal bounds alone do not identify a returned value. Require the same
  // capturing instruction and source as well. Neither this rename
  // nor a distinct capture ID establishes freshness or non-aliasing.
  const auto Source = [&](const FunctionContext &Owner, uint64_t Capture) {
    auto It = CaptureIndex.lower_bound(
        std::tuple(Owner.ID, size_t{0}, uint64_t{0}, uint64_t{0}, uint64_t{0}));
    for (; It != CaptureIndex.end() && std::get<0>(It->first) == Owner.ID; ++It)
      if (It->second == Capture)
        return It;
    return CaptureIndex.end();
  };
  const auto AS = Source(Original, A.Value);
  const auto BS = Source(Replacement, B.Value);
  if (AS == CaptureIndex.end() || BS == CaptureIndex.end() ||
      std::tie(std::get<1>(AS->first), std::get<2>(AS->first),
               std::get<3>(AS->first), std::get<4>(AS->first)) !=
          std::tie(std::get<1>(BS->first), std::get<2>(BS->first),
                   std::get<3>(BS->first), std::get<4>(BS->first)))
    return NoBinding;
  const auto Rename = [&](RegisterValue Value) {
    if (Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
        Value.Value == B.Value)
      Value.Value = A.Value;
    return Value;
  };
  const auto &AP = Original.Return->Postconditions;
  const auto &BP = Replacement.Return->Postconditions;
  // Include the temporary maps used while applying/renaming typed cells.
  // Applying a postcondition also builds raw byte runs; those are redundant
  // with the checked typed cells below, but their workspace is still charged.
  constexpr uint64_t RawCellBytes =
      sizeof(std::pair<const va_t, std::vector<uint8_t>>) + 4 * sizeof(void *) +
      sizeof(uint64_t);
  const uint64_t Bytes =
      3 * sizeof(ScratchState) +
      3 * Replacement.Return->Scratch.Values.retainedByteEstimate() +
      4 * (AP.retainedByteEstimate() + BP.retainedByteEstimate() +
           (AP.size() + BP.size()) * RawCellBytes);
  if (auto Error = retain(Bytes))
    return std::move(Error);
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
  auto Returned = Replacement.Return->Scratch.Values;
  if (!Returned.translateFrameCoordinates(*Delta))
    return NoBinding;
  Returned.transformSymbols(Rename);
  if (Returned != Original.Return->Scratch.Values)
    return NoBinding;
  ScratchState ActualA, ActualB;
  ActualA.Values.setCoordinates(Coordinates);
  ActualB.Values.setCoordinates(Coordinates);
  if (AP.apply(ActualA, Original.Input.Registers, Program) != AP.size() ||
      BP.apply(ActualB, Replacement.Input.Registers, Program) != BP.size() ||
      ActualA.Values.size() != AP.size() ||
      ActualB.Values.size() != BP.size() ||
      !ActualB.Values.translateFrameCoordinates(*Delta))
    return NoBinding;
  ActualB.Values.transformSymbols(Rename);
  if (ActualA.Values != ActualB.Values)
    return NoBinding;
  return CallXCompletedResultBinding{*Delta, B.Value, A.Value};
}

llvm::Expected<bool>
ContextFlow::generalizeRedundantContext(size_t Entry, const ContextState &Input,
                                        std::optional<RecursionRetry> Retry,
                                        bool RootRequest) {
  if (ActiveEntries.contains(Program.Med.Blocks[Entry].StartSlot))
    return false;
  const auto &Variants = Specializations.at(Entry);
  // Favor a changed image argument when the retained variants repeat one.
  // For forwarding wrappers, also explore an image binding absent from every
  // variant, once per entry register. Wrappers have no sites of their own;
  // preserve the existing demand order of functions that own CALLX sites.
  // The generic node remembers explored registers across evictions. These
  // select work only; image addresses supply no target or alias proof. A first
  // captured binding can likewise demand one exploration per entry register,
  // after all retained variants used literal, frame or unknown values.
  auto &Generic = *GenericContexts.at(Entry);
  const auto UnknownRoot = [&](const FunctionContext &Candidate) {
    return !Retry && Candidate.IsRoot && Candidate.Complete &&
           Candidate.Published && Candidate.RootGeneration < RootGeneration &&
           Candidate.Input.ValidatedInputBytesIntact ==
               Generic.Input.ValidatedInputBytesIntact &&
           Candidate.Input.ValidatedInputLayoutIntact ==
               Generic.Input.ValidatedInputLayoutIntact &&
           Candidate.Input.ValidatedInputCountWordIntact ==
               Generic.Input.ValidatedInputCountWordIntact &&
           Candidate.Input.CompletedPrefix == Generic.Input.CompletedPrefix &&
           Candidate.Input.Registers == Generic.Input.Registers &&
           Candidate.Input.Scratch == Generic.Input.Scratch;
  };
  const bool RootDemand = llvm::any_of(
      Variants, [&](const auto *Candidate) { return UnknownRoot(*Candidate); });
  // A standalone unknown-input root still follows locally known call inputs,
  // unlike generic mode. It can demand its one ordinary exploration by
  // coalescing equal completed callers under the same preservation checks.
  const bool NewUnknownRoot =
      RootRequest &&
      Input.ValidatedInputBytesIntact ==
          Generic.Input.ValidatedInputBytesIntact &&
      Input.ValidatedInputLayoutIntact ==
          Generic.Input.ValidatedInputLayoutIntact &&
      Input.ValidatedInputCountWordIntact ==
          Generic.Input.ValidatedInputCountWordIntact &&
      Input.CompletedPrefix == Generic.Input.CompletedPrefix &&
      Input.Registers == Generic.Input.Registers &&
      Input.Scratch == Generic.Input.Scratch;
  bool NewImageArgument = false;
  bool UnrepresentedImageBinding = false;
  uint16_t NewImageRegisters = 0;
  uint16_t NewCapturedRegisters = 0;
  uint16_t NewFrameRegisters = 0;
  uint16_t NewScalarRegisters = 0;
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    const auto Value = Input.Registers[R].singleton();
    // A new scalar selector can use space occupied by equal completed object
    // results. This does not enable opaque-result eviction or input reuse.
    if (!Retry && Generic.Sites.empty() && R != kFramePointerRegister &&
        Value.ValueKind == RegisterValue::Kind::Constant &&
        !Program.ExecutableImage.findRegion(Value.Value, 1, true) &&
        llvm::all_of(Variants, [&](const auto *Variant) {
          const auto Old = Variant->Input.Registers[R].singleton();
          return Old.ValueKind == RegisterValue::Kind::Constant && Old != Value;
        }))
      NewScalarRegisters |= registerBit(R);
    if (R != kFramePointerRegister &&
        Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
        !(Generic.ExploredCapturedRegisters & registerBit(R)) &&
        llvm::all_of(Variants, [&](const auto *Variant) {
          return llvm::none_of(
              Variant->Input.Registers[R].values(), [](const auto &Old) {
                return Old.ValueKind == RegisterValue::Kind::SymbolicAddress;
              });
        }))
      NewCapturedRegisters |= registerBit(R);
    // A forwarding wrapper can pin all variants on snapshots of one frame
    // descriptor. Explore a distinct descriptor once per entry register only
    // when the retained known bindings agree; frame membership is not an
    // alias proof and does not change the replacement obligations below.
    if (Generic.Sites.empty() && R != kFramePointerRegister &&
        Value.ValueKind == RegisterValue::Kind::StackAddress &&
        !(Generic.ExploredFrameRegisters & registerBit(R))) {
      const auto Known = llvm::find_if(Variants, [&](const auto *Variant) {
        const auto Old = Variant->Input.Registers[R].singleton();
        return Old.ValueKind == RegisterValue::Kind::StackAddress &&
               Old.Value == Value.Value && Old != Value;
      });
      if (Known != Variants.end() &&
          llvm::all_of(Variants, [&](const auto *Variant) {
            return Variant->Input.Registers[R].unknown() ||
                   Variant->Input.Registers[R] == (*Known)->Input.Registers[R];
          }))
        NewFrameRegisters |= registerBit(R);
    }
    if (R == kFramePointerRegister ||
        Value.ValueKind != RegisterValue::Kind::Constant ||
        !Program.ExecutableImage.findRegion(Value.Value, 1, true))
      continue;
    const bool Absent =
        std::all_of(Variants.begin(), Variants.end(), [&](const auto *Variant) {
          if (Variant->Input.Registers[R].unknown())
            return true;
          const auto Old = Variant->Input.Registers[R].singleton();
          return Old.ValueKind == RegisterValue::Kind::Constant &&
                 Old != Value &&
                 Program.ExecutableImage.findRegion(Old.Value, 1, true);
        });
    if (!Absent)
      continue;
    UnrepresentedImageBinding |= Generic.Sites.empty();
    const auto Known = std::find_if(
        Variants.begin(), Variants.end(), [&](const auto *Variant) {
          return !Variant->Input.Registers[R].unknown();
        });
    NewImageArgument |=
        Known != Variants.end() &&
        std::all_of(Variants.begin(), Variants.end(), [&](const auto *Variant) {
          return Variant->Input.Registers[R].unknown() ||
                 Variant->Input.Registers[R] == (*Known)->Input.Registers[R];
        });
    if (Generic.Sites.empty() &&
        !(Generic.ExploredImageRegisters & registerBit(R)))
      NewImageRegisters |= registerBit(R);
  }
  // A first completed array relation may distinguish a caller even when its
  // scalar inputs resemble retained opaque variants. Offer an old variant to
  // the ordinary replacement checks without increasing the per-entry cap.
  const bool NewCompletedPrefix =
      !Retry && Input.CompletedPrefix &&
      llvm::none_of(Variants, [&](const auto *Variant) {
        return Variant->Input.CompletedPrefix == Input.CompletedPrefix;
      });
  const bool OnlyPreciseSiblingResult =
      !Retry && !NewImageArgument && !NewImageRegisters &&
      !NewCapturedRegisters && !NewFrameRegisters && !NewCompletedPrefix;
  const bool OnlyRootDemand = OnlyPreciseSiblingResult &&
                              !UnrepresentedImageBinding && !NewScalarRegisters;
  if (OnlyRootDemand && !RootDemand && !NewUnknownRoot)
    return false;
  // Replacing an old incoming edge must leave the caller transfer unchanged.
  // Start with the opaque-memory case: no returned cells or affine return
  // origins can be lost, and the scalar result must agree exactly.
  const auto OpaqueReturn = [](const FunctionContext &Context) {
    if (!Context.Complete || !Context.Return || Context.TaggedReturn ||
        !Context.Effects.Unknown || !Context.Return->Scratch.empty() ||
        Context.Return->Postconditions.size() ||
        Context.Return->Postconditions.copyCount())
      return false;
    for (const auto &Origin : Context.Return->Origins[0].values())
      if (Origin.ValueKind != RegisterValue::Kind::Constant &&
          Origin.ValueKind != RegisterValue::Kind::UnsignedRange)
        return false;
    return std::none_of(Context.Return->Registers[0].values().begin(),
                        Context.Return->Registers[0].values().end(),
                        [](const RegisterValue &Value) {
                          return Value.ValueKind ==
                                 RegisterValue::Kind::StackAddress;
                        });
  };
  const bool GenericOpaque = OpaqueReturn(Generic);
  const bool TaggedSiblingDemand =
      NewCompletedPrefix && llvm::any_of(Variants, [](const auto *Variant) {
        return Variant->Complete && Variant->Return && Variant->TaggedReturn;
      });
  if (!GenericOpaque && !NewScalarRegisters && !TaggedSiblingDemand)
    return false;
  if (Retry && Generic.Return->InputExpressions[kReturnRegister])
    return false;

  using TargetCoordinates = std::tuple<size_t, size_t, size_t, va_t>;
  using TargetKey = std::pair<TargetCoordinates, const CallXContextEvidence *>;
  // Equal target addresses do not preserve distinct input/load conditions.
  // Borrow the stable proof steps during this comparison instead of copying
  // their value sets into another retained representation.
  const auto TargetLess = [](const TargetKey &A, const TargetKey &B) {
    if (A.first != B.first)
      return A.first < B.first;
    const auto &Left = *A.second;
    const auto &Right = *B.second;
    if (Left.CallerSeededFirstCall != Right.CallerSeededFirstCall)
      return Left.CallerSeededFirstCall < Right.CallerSeededFirstCall;
    if (Left.InputExpressionValues.empty() ||
        Right.InputExpressionValues.empty())
      return Left.InputExpressionValues.size() <
             Right.InputExpressionValues.size();
    if (Left.InputExpression != Right.InputExpression)
      return Left.InputExpression < Right.InputExpression;
    const auto ValuesLess = [](const ProvenValueSet &A,
                               const ProvenValueSet &B) {
      return std::lexicographical_compare(
          A.values().begin(), A.values().end(), B.values().begin(),
          B.values().end(), [](const auto &A, const auto &B) {
            return std::tie(A.ValueKind, A.Value, A.Offset) <
                   std::tie(B.ValueKind, B.Value, B.Offset);
          });
    };
    return std::lexicographical_compare(
        Left.InputExpressionValues.begin(), Left.InputExpressionValues.end(),
        Right.InputExpressionValues.begin(), Right.InputExpressionValues.end(),
        [&](const auto &A, const auto &B) {
          if (A.Expression != B.Expression)
            return A.Expression < B.Expression;
          if (A.Inputs != B.Inputs)
            return ValuesLess(A.Inputs, B.Inputs);
          return ValuesLess(A.Values, B.Values);
        });
  };
  std::set<TargetKey, decltype(TargetLess)> Required(TargetLess),
      Covered(TargetLess);
  constexpr uint64_t TargetBytes = sizeof(TargetKey) + 4 * sizeof(void *);
  uint64_t TemporaryBytes = 0;
  const auto Release =
      llvm::scope_exit([&] { RetainedBytes -= TemporaryBytes; });
  const auto ClearTargets = [&](auto &Targets) {
    const uint64_t Bytes = Targets.size() * TargetBytes;
    RetainedBytes -= Bytes;
    TemporaryBytes -= Bytes;
    Targets.clear();
  };
  // Stable-ID traversal storage is charged with each context ID, as for root
  // publication and orphan reclamation. Target keys are charged separately.
  std::vector<bool> Seen(Contexts.size());
  std::vector<size_t> Pending;
  Pending.reserve(Contexts.size());
  const auto AddSites = [&](const FunctionContext &Context, auto &Targets,
                            const ContextCall *Edge = nullptr,
                            bool SharedRequired =
                                false) -> llvm::Expected<bool> {
    size_t Instantiated = 0;
    for (const auto &Template : Context.Sites) {
      const auto &Site =
          Edge && Instantiated < Edge->InputExpressionTargets.size() &&
                  Edge->InputExpressionTargets[Instantiated].CallXSlot ==
                      Template.CallXSlot
              ? Edge->InputExpressionTargets[Instantiated++]
              : Template;
      // A union is a different proof from separate singleton contexts. An
      // unrelated union cannot cover a required singleton in the root scan.
      if (Site.TargetValueAlternatives.values().size() > 1) {
        if (SharedRequired)
          continue;
        return false;
      }
      if (!Site.TargetAddress)
        continue;
      const auto &Caller = Edge ? *Contexts[Edge->CallerSummaryID] : Context;
      const size_t CallerEntry =
          Program.Med.Blocks[Caller.EntryBlock].StartSlot;
      const size_t CallerSlot = Edge ? Edge->CallerSlot : CallerEntry;
      TargetKey Key{TargetCoordinates{CallerEntry, CallerSlot, Site.CallXSlot,
                                      *Site.TargetAddress},
                    &Site};
      if (SharedRequired) {
        const auto Needed = Required.find(Key);
        // The exact retained witness must survive through another root.
        // Equal addresses from differently constrained summaries do not
        // establish that the retiring root's evidence remains available.
        if (Needed == Required.end() || Needed->second != &Site)
          continue;
      }
      if (Targets.insert(Key).second) {
        if (auto Error = retain(TargetBytes))
          return std::move(Error);
        TemporaryBytes += TargetBytes;
      }
    }
    return true;
  };
  const auto CollectTargets = [&](const FunctionContext &Start, size_t Excluded,
                                  auto &Targets) -> llvm::Expected<bool> {
    std::fill(Seen.begin(), Seen.end(), false);
    Pending.clear();
    Pending.push_back(Start.ID);
    Seen[Start.ID] = true;
    auto Added = AddSites(Start, Targets);
    if (!Added || !*Added)
      return Added;
    for (size_t I = 0; I < Pending.size(); ++I)
      for (const auto &Edge : Contexts[Pending[I]]->Calls) {
        if (!Edge.CalleeSummaryID)
          continue;
        if (*Edge.CalleeSummaryID == Excluded)
          return false;
        const auto &Child = *Contexts[*Edge.CalleeSummaryID];
        // Legacy dispatch suppresses the immediate child's target evidence;
        // its subsequent summary edges are still traversed by the report.
        if (!Edge.LegacyRuntime) {
          auto Added = AddSites(Child, Targets, &Edge);
          if (!Added || !*Added)
            return Added;
        }
        if (!Seen[Child.ID]) {
          Seen[Child.ID] = true;
          Pending.push_back(Child.ID);
        }
      }
    return true;
  };
  const auto SharedRootProofsSurvive =
      [&](size_t Excluded) -> llvm::Expected<bool> {
    ClearTargets(Covered);
    std::fill(Seen.begin(), Seen.end(), false);
    Pending.clear();
    for (const auto &Context : Contexts)
      if (Context && Context->IsRoot && Context->Complete &&
          Context->Published && Context->ID != Excluded) {
        auto Added = AddSites(*Context, Covered, nullptr, true);
        if (!Added)
          return Added.takeError();
        Seen[Context->ID] = true;
        Pending.push_back(Context->ID);
      }
    for (size_t I = 0; I < Pending.size() && Covered.size() != Required.size();
         ++I)
      for (const auto &Edge : Contexts[Pending[I]]->Calls) {
        if (!Edge.CalleeSummaryID || *Edge.CalleeSummaryID == Excluded)
          continue;
        const auto &Child = *Contexts[*Edge.CalleeSummaryID];
        if (!Edge.LegacyRuntime) {
          auto Added = AddSites(Child, Covered, &Edge, true);
          if (!Added)
            return Added.takeError();
        }
        if (!Seen[Child.ID]) {
          Seen[Child.ID] = true;
          Pending.push_back(Child.ID);
        }
      }
    return Covered.size() == Required.size();
  };
  const auto IndependentlyPublished = [&](const FunctionContext &Sibling,
                                          size_t Excluded) {
    if (Sibling.IsRoot)
      return true;
    std::fill(Seen.begin(), Seen.end(), false);
    Pending.clear();
    for (const auto &Context : Contexts)
      if (Context && Context->IsRoot && Context->ID != Excluded) {
        Seen[Context->ID] = true;
        Pending.push_back(Context->ID);
      }
    for (size_t I = 0; I < Pending.size(); ++I)
      for (const auto &Edge : Contexts[Pending[I]]->Calls)
        if (Edge.CalleeSummaryID && *Edge.CalleeSummaryID != Excluded) {
          if (*Edge.CalleeSummaryID == Sibling.ID && !Edge.LegacyRuntime)
            return true;
          if (!Seen[*Edge.CalleeSummaryID]) {
            Seen[*Edge.CalleeSummaryID] = true;
            Pending.push_back(*Edge.CalleeSummaryID);
          }
        }
    return false;
  };

  // Preserve the established replacement order before considering an opaque
  // projection. An earlier projection can otherwise consume space that an
  // equivalent opaque sibling would have released for a later caller.
  for (size_t Selection = 0; Selection < 2 * Variants.size(); ++Selection) {
    const bool ProjectOpaqueMemory = Selection >= Variants.size();
    auto *Candidate = Variants[Selection % Variants.size()];
    // This path can only retarget a completed edge to an equal, already
    // published specialized sibling. The generic input epoch is irrelevant
    // to that graph rewrite; sibling epochs are checked below.
    const bool TaggedSiblingResult =
        NewCompletedPrefix && Candidate->Complete && Candidate->Return &&
        Candidate->TaggedReturn && !Candidate->Return->Nullable &&
        Candidate->Return->DefinedCaptures.empty() &&
        Candidate->TaggedReturn->ConditionalCaptures.empty() &&
        llvm::all_of(Candidate->TaggedReturn->Cases, [](const auto &Case) {
          return Case.DefinedCaptures.empty();
        });
    // Generic summaries have no checked-entry epoch. A completed edge may be
    // retargeted only to a summary with the same input condition. The callee's
    // unwindowed-write effect was already consumed by each completed caller;
    // this graph rewrite does not replay its memory transfer.
    if (!TaggedSiblingResult && Candidate->Input.ValidatedInputBytesIntact !=
                                    Generic.Input.ValidatedInputBytesIntact)
      continue;
    if (!TaggedSiblingResult && Candidate->Input.ValidatedInputLayoutIntact !=
                                    Generic.Input.ValidatedInputLayoutIntact)
      continue;
    if (!TaggedSiblingResult &&
        Candidate->Input.ValidatedInputCountWordIntact !=
            Generic.Input.ValidatedInputCountWordIntact)
      continue;
    if (!TaggedSiblingResult &&
        Candidate->Input.CompletedPrefix != Generic.Input.CompletedPrefix)
      continue;
    const bool ReplaceRoot = UnknownRoot(*Candidate);
    if ((Retry && Candidate != Retry->Summary) ||
        (!Retry && (!Candidate->Published ||
                    Candidate->RootGeneration == RootGeneration)) ||
        (Candidate->IsRoot && !ReplaceRoot) ||
        (OnlyRootDemand && !ReplaceRoot && !NewUnknownRoot))
      continue;
    const bool ObjectResult =
        NewScalarRegisters && hasCompletedObjectResult(*Candidate);
    const bool OpaqueResult = GenericOpaque && OpaqueReturn(*Candidate);
    // A tagged result can release space only to an independently published
    // sibling with the same complete partition and no context-owned capture.
    // A generic result does not own those conditional output cells.
    if (!ObjectResult && !TaggedSiblingResult &&
        (!OpaqueResult ||
         (OnlyPreciseSiblingResult && !UnrepresentedImageBinding &&
          !ReplaceRoot && !NewUnknownRoot)))
      continue;
    const bool GenericKeepsResult =
        OpaqueResult &&
        Candidate->Return->Registers[0] == Generic.Return->Registers[0] &&
        Candidate->Return->Origins[0] == Generic.Return->Origins[0];
    // Further image inputs can use redundant, more precise completed results.
    // Repeated opaque results keep the original once-per-register demand.
    if ((Retry && !GenericKeepsResult) ||
        (OnlyPreciseSiblingResult && GenericKeepsResult && !ReplaceRoot &&
         !NewUnknownRoot))
      continue;
    // A generic replacement must preserve the node's own caller proofs.
    // Otherwise only an already computed, independently published sibling
    // with equal results can own these completed incoming edges. Its input
    // key is unchanged: this does not authorize reuse for a new caller.
    const bool GenericKeepsSites = !std::any_of(
        Candidate->Sites.begin(), Candidate->Sites.end(),
        [&](const auto &Site) {
          return Site.TargetAddress &&
                 std::none_of(
                     Generic.Sites.begin(), Generic.Sites.end(),
                     [&](const auto &Replacement) {
                       return Replacement.CallXSlot == Site.CallXSlot &&
                              Replacement.TargetAddress == Site.TargetAddress;
                     });
        });
    const bool GenericEquivalent = GenericKeepsResult && GenericKeepsSites;
    if (ProjectOpaqueMemory && (!OpaqueResult || GenericEquivalent))
      continue;
    if (!GenericEquivalent && (Retry || ReplaceRoot))
      continue;
    const auto SameSites = [&](const FunctionContext &Sibling) {
      if (Candidate->Sites.size() != Sibling.Sites.size())
        return false;
      return std::equal(
          Candidate->Sites.begin(), Candidate->Sites.end(),
          Sibling.Sites.begin(), [](const auto &A, const auto &B) {
            return A.CallXSlot == B.CallXSlot && A.Result == B.Result &&
                   A.TargetAddress == B.TargetAddress &&
                   A.TargetSlot == B.TargetSlot &&
                   A.TargetIsContinuation == B.TargetIsContinuation &&
                   A.TargetValueAlternatives == B.TargetValueAlternatives &&
                   A.InputExpression == B.InputExpression &&
                   A.InputExpressionValues.empty() &&
                   B.InputExpressionValues.empty() &&
                   std::tie(A.Missing.Kind, A.Missing.Slot, A.Missing.Address,
                            A.Missing.Coordinate, A.Missing.InputRegister) ==
                       std::tie(B.Missing.Kind, B.Missing.Slot,
                                B.Missing.Address, B.Missing.Coordinate,
                                B.Missing.InputRegister);
          });
    };
    ClearTargets(Required);
    auto Collected = CollectTargets(*Candidate, Candidate->ID, Required);
    if (!Collected)
      return Collected.takeError();
    if (!*Collected)
      continue;
    bool Redundant = GenericEquivalent && Required.empty();
    FunctionContext *Replacement = &Generic;
    std::optional<CallXCompletedResultBinding> ResultBinding;
    for (auto *Sibling : Specializations.at(Entry)) {
      if (Redundant)
        break;
      if (Sibling == Candidate || !Sibling->Complete || !Sibling->Published ||
          Sibling->Input.ValidatedInputBytesIntact !=
              Candidate->Input.ValidatedInputBytesIntact ||
          Sibling->Input.ValidatedInputLayoutIntact !=
              Candidate->Input.ValidatedInputLayoutIntact ||
          Sibling->Input.ValidatedInputCountWordIntact !=
              Candidate->Input.ValidatedInputCountWordIntact ||
          Sibling->Input.CompletedPrefix != Candidate->Input.CompletedPrefix)
        continue;
      std::optional<CallXCompletedResultBinding> Binding;
      if (ObjectResult) {
        if (!SameSites(*Sibling))
          continue;
        auto Matched = completedObjectBinding(*Candidate, *Sibling);
        if (!Matched)
          return Matched.takeError();
        if (!*Matched)
          continue;
        Binding = **Matched;
      } else if (TaggedSiblingResult) {
        // Completed callers already consumed their own returned scratch.
        // Retarget only the proof edge; the sibling's input key is unchanged
        // and cannot replay its scratch for a different incoming state.
        if (!Sibling->TaggedReturn ||
            *Sibling->TaggedReturn != *Candidate->TaggedReturn ||
            !Sibling->Return || Sibling->Return->Nullable ||
            !Sibling->Return->DefinedCaptures.empty() ||
            Sibling->Return->Registers[0] != Candidate->Return->Registers[0] ||
            Sibling->Return->Origins[0] != Candidate->Return->Origins[0] ||
            Sibling->Return->InputExpressions[0] !=
                Candidate->Return->InputExpressions[0] ||
            Sibling->Return->Postconditions !=
                Candidate->Return->Postconditions ||
            Sibling->Effects.Unknown != Candidate->Effects.Unknown ||
            Sibling->Effects.WritesFrames != Candidate->Effects.WritesFrames ||
            Sibling->Effects.Writes != Candidate->Effects.Writes ||
            Sibling->ReadEffects != Candidate->ReadEffects ||
            Sibling->MayHaveUnwindowedInputWrite !=
                Candidate->MayHaveUnwindowedInputWrite ||
            !SameSites(*Sibling))
          continue;
      } else if (!GenericEquivalent &&
                 (!Sibling->Return || Sibling->TaggedReturn ||
                  ProjectOpaqueMemory == OpaqueReturn(*Sibling) ||
                  Sibling->Return->Registers[0] !=
                      Candidate->Return->Registers[0] ||
                  Sibling->Return->Origins[0] !=
                      Candidate->Return->Origins[0] ||
                  Sibling->Return->InputExpressions[0] !=
                      Candidate->Return->InputExpressions[0] ||
                  !SameSites(*Sibling)))
        continue;
      ClearTargets(Covered);
      auto Collected = CollectTargets(*Sibling, Candidate->ID, Covered);
      if (!Collected)
        return Collected.takeError();
      if (!*Collected ||
          !std::includes(Covered.begin(), Covered.end(), Required.begin(),
                         Required.end(), TargetLess) ||
          !IndependentlyPublished(*Sibling, Candidate->ID))
        continue;
      Redundant = true;
      ResultBinding = Binding;
      if (!GenericEquivalent)
        Replacement = Sibling;
    }
    if (!Redundant && ReplaceRoot) {
      auto CoveredElsewhere = SharedRootProofsSurvive(Candidate->ID);
      if (!CoveredElsewhere)
        return CoveredElsewhere.takeError();
      Redundant = *CoveredElsewhere;
    }
    // An unknown-input forwarding root can hand its completed outgoing
    // proof graph to the generic root with exactly the same entry facts.
    // Keep both sets of edges and the conservative generic memory result.
    // Own sites and instantiated input proofs retain their original owner.
    const bool TransferRootCalls =
        !Redundant && ReplaceRoot && GenericEquivalent &&
        Candidate->Sites.empty() && Generic.Sites.empty() &&
        llvm::all_of(Candidate->Calls, [](const auto &Edge) {
          return Edge.InputExpressionTargets.empty();
        });
    if (!Redundant && !TransferRootCalls)
      continue;
    // Do not rewrite an edge in a graph whose fixed point is still being
    // computed. Completed old callers receive the same ABI facts above.
    bool ActiveCaller = false;
    for (const auto &Context : Contexts)
      if (Context)
        for (const auto &Edge : Context->Calls) {
          if (Edge.CalleeSummaryID != Candidate->ID)
            continue;
          ActiveCaller |= !Context->Complete;
          int64_t Offset;
          if (ResultBinding && Edge.CompletedResultBinding &&
              llvm::AddOverflow(ResultBinding->FrameOffset,
                                Edge.CompletedResultBinding->FrameOffset,
                                Offset))
            ActiveCaller = true;
        }
    if (ActiveCaller)
      continue;
    if (Retry) {
      constexpr uint64_t Bytes =
          sizeof(decltype(RetriedUnblockedCalls)::value_type) +
          4 * sizeof(void *);
      if (auto Error = retain(Bytes))
        return std::move(Error);
      RetriedUnblockedCalls.emplace(Entry, Retry->CalleeEntry);
    }
    if (TransferRootCalls) {
      const uint64_t CallBytes = Candidate->Calls.size() * sizeof(ContextCall);
      if (auto Error = retain(CallBytes))
        return std::move(Error);
      Generic.RetainedBytes += CallBytes;
      for (auto &Edge : Candidate->Calls) {
        Edge.CallerSummaryID = Generic.ID;
        Generic.Calls.push_back(std::move(Edge));
      }
      // Ownership moves; each child's incoming reference remains live.
      Candidate->Calls.clear();
      Generic.HasTargetEvidence |= Candidate->HasTargetEvidence;
    }
    const bool WasPublished = Candidate->Published;
    for (const auto &Context : Contexts)
      if (Context)
        for (auto &Edge : Context->Calls)
          if (Edge.CalleeSummaryID == Candidate->ID) {
            // These callers already consumed the original opaque memory
            // transfer. A sibling with the same scalar return and complete
            // target witnesses can own their proof graph, but its additional
            // memory facts do not apply retroactively to these old inputs.
            Edge.CompletedOpaqueMemory |=
                OpaqueResult && !OpaqueReturn(*Replacement);
            Edge.CalleeSummaryID = Replacement->ID;
            Edge.GeneralizedInputs = Replacement->Generic;
            Edge.InputGeneralization =
                Retry ? CallXInputGeneralization::ReplacedRecursiveContext
                : Replacement->Generic
                    ? CallXInputGeneralization::SpecializationLimit
                    : CallXInputGeneralization::EquivalentSpecializedResults;
            for (auto &Site : Edge.InputExpressionTargets)
              Site.SummaryID = Replacement->ID;
            if (ResultBinding) {
              auto Binding = *ResultBinding;
              if (Edge.CompletedResultBinding) {
                Binding.FrameOffset += Edge.CompletedResultBinding->FrameOffset;
                Binding.OriginalCapture =
                    Edge.CompletedResultBinding->OriginalCapture;
              }
              Edge.CompletedResultBinding = Binding;
            } else {
              Edge.PreservedOlderFrames = false;
              Edge.AppliedMemoryEffects = false;
              Edge.AppliedStoredValues = 0;
              Edge.InstantiatedReturnInputExpression = false;
            }
            ++Replacement->IncomingReferences;
            --Candidate->IncomingReferences;
          }
    // The generic root already retains this entry's unknown-input coverage.
    // A precise root is redundant only after the same output and complete
    // proof-graph obligations as any completed incoming edge have passed.
    // Independent roots or the transferred graph keep its concrete targets.
    Candidate->IsRoot = false;
    Candidate->Published = false;
    Pending.clear();
    Pending.push_back(Candidate->ID);
    for (size_t I = 0; I < Pending.size(); ++I)
      reclaimContext(*Contexts[Pending[I]], &Pending, true);
    Generic.ExploredImageRegisters |= NewImageRegisters;
    Generic.ExploredCapturedRegisters |= NewCapturedRegisters;
    Generic.ExploredFrameRegisters |= NewFrameRegisters;
    if (WasPublished)
      ++GeneralizedPublishedSummaries;
    if (Retry)
      ++UnblockedRecursionRetries;
    return true;
  }
  return false;
}

ContextState ContextFlow::genericInput() const {
  ContextState Input;
  Input.Scratch.Values.setCoordinates(Coordinates);
  if (!versionHasFeature(Program.Low.TheVersion,
                         VersionFeature::ManualStackFrames))
    Input.Registers[kFramePointerRegister] = RegisterValue{
        RegisterValue::Kind::StackAddress,
        initialFramePointer(Program.Low.TheVersion, Program.Config), 0};
  return Input;
}

llvm::Error ContextFlow::widenCapturedState(ContextState &State, size_t Owner,
                                            size_t NextOrder) {
  // Build this lookup once for all register and memory lanes. Walking an
  // object's byte cells for every occurrence would make buffer widening
  // quadratic. The temporary index uses the existing retained-state budget.
  const uint64_t Bytes = sizeof(std::vector<uint64_t>) +
                         2 * State.Scratch.Values.size() * sizeof(uint64_t);
  if (auto Error = retain(Bytes))
    return Error;
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
  std::vector<uint64_t> WordObjects;
  WordObjects.reserve(State.Scratch.Values.size());
  State.Scratch.Values.visitCells([&](const auto &Address, const auto &) {
    if (Address.ValueKind == RegisterValue::Kind::SymbolicAddress)
      WordObjects.push_back(Address.Value);
  });
  llvm::sort(WordObjects);
  WordObjects.erase(std::unique(WordObjects.begin(), WordObjects.end()),
                    WordObjects.end());
  widenCapturedValues(State, *CapturedAddresses, CaptureDefinitions, Owner,
                      NextOrder, WordObjects);
  return llvm::Error::success();
}

llvm::Expected<RegisterValue>
ContextFlow::captureAddress(size_t Owner, size_t Slot, uint64_t Source,
                            UnsignedValueRange Bounds) {
  const auto Key = std::tuple(Owner, Slot, Source, Bounds.Lower, Bounds.Upper);
  if (const auto It = CaptureIndex.find(Key); It != CaptureIndex.end())
    return RegisterValue{RegisterValue::Kind::SymbolicAddress, It->second, 0};
  const uint64_t Bytes =
      2 * sizeof(UnsignedValueRange) + 2 * sizeof(CaptureDefinition) +
      sizeof(decltype(CaptureIndex)::value_type) + 6 * sizeof(void *);
  if (auto Error = retain(Bytes))
    return std::move(Error);
  const size_t ID = CapturedAddresses->size();
  CaptureIndex.emplace(Key, ID);
  CapturedAddresses->push_back(Bounds);
  const size_t Block = std::prev(ByEntry.upper_bound(Slot))->second;
  CaptureDefinitions.push_back({Owner, BlockOrder[Block]});
  return RegisterValue{RegisterValue::Kind::SymbolicAddress, ID, 0};
}

llvm::Error ContextFlow::captureStoredReturn(const FunctionContext &Owner,
                                             const MedInstruction &Instruction,
                                             ContextState &State,
                                             CaptureBinding Bind) {
  if (!StoredReturnValues[Instruction.Slot])
    return llvm::Error::success();
  const unsigned Source = Instruction.Src;
  const auto Value = State.Registers[Source].singleton();
  if (Value.ValueKind != RegisterValue::Kind::UnsignedRange ||
      !hasHeapAddressLowerBound(Value.Value))
    return llvm::Error::success();
  // Name the stored value before transfer so the cell and later return share
  // one identity. Replayed paths bind that definition through each call site;
  // two invocations of the same store must not name the same runtime value.
  auto Capture = captureAddress(Owner.ID, Instruction.Slot, Source,
                                *unsignedValueRange(Value));
  if (!Capture)
    return Capture.takeError();
  if (Bind) {
    Capture = Bind(*Capture);
    if (!Capture)
      return Capture.takeError();
  }
  const auto Origin = State.Origins[Source].singleton();
  for (unsigned R = 0; R < kRegisterCount; ++R)
    if (R == Source ||
        (hasValueIdentity(Origin) && State.Origins[R].singleton() == Origin)) {
      State.Registers[R] = *Capture;
      State.Origins[R] = *Capture;
    }
  State.defineCapture(Capture->Value);
  return llvm::Error::success();
}

llvm::Error ContextFlow::computeInputDependencies() {
  const size_t Count = Program.Med.Blocks.size();
  InputRegisters.resize(Count);
  ReturnCarriers.resize(Count);
  LiveCallReturns.resize(Program.Low.Instructions.size(), true);
  StoredReturnValues.resize(Program.Low.Instructions.size());
  ReadsMemory.resize(Count);
  ContainsCalls.resize(Count);
  ReachesCallX.resize(Count);
  if (auto Error = retain(Count * (2 * sizeof(uint16_t) + 3 * sizeof(bool)) +
                          (LiveCallReturns.capacity() +
                           StoredReturnValues.capacity() + kBitsPerByte - 1) /
                              kBitsPerByte))
    return Error;
  // Direct call dependencies participate in the same monotone fixed point as
  // CFG successors. Unknown calls conservatively read every register/memory.
  std::vector<size_t> ReverseOffsets(Count + 1);
  for (size_t ID = 0; ID < Count; ++ID) {
    for (size_t E = Offsets[ID]; E < Offsets[ID + 1]; ++E)
      ++ReverseOffsets[Successors[E] + 1];
    const auto &Block = Program.Med.Blocks[ID];
    for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot)
      if (const auto *I = Index.find(Slot);
          I && I->Call == CallKind::Internal && I->CallTarget &&
          ByEntry.contains(*I->CallTarget))
        ++ReverseOffsets[ByEntry.at(*I->CallTarget) + 1];
  }
  std::partial_sum(ReverseOffsets.begin(), ReverseOffsets.end(),
                   ReverseOffsets.begin());
  std::vector<size_t> Reverse(ReverseOffsets.back());
  auto Next = ReverseOffsets;
  for (size_t ID = 0; ID < Count; ++ID) {
    for (size_t E = Offsets[ID]; E < Offsets[ID + 1]; ++E)
      Reverse[Next[Successors[E]]++] = ID;
    const auto &Block = Program.Med.Blocks[ID];
    for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot)
      if (const auto *I = Index.find(Slot);
          I && I->Call == CallKind::Internal && I->CallTarget &&
          ByEntry.contains(*I->CallTarget))
        Reverse[Next[ByEntry.at(*I->CallTarget)]++] = ID;
  }
  const uint64_t Bytes =
      (Reverse.size() + 2 * ReverseOffsets.size() + Count) * sizeof(size_t) +
      Count;
  if (auto Error = retain(Bytes))
    return Error;
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
  std::vector<bool> Queued(Count, true);
  std::deque<size_t> Worklist;
  for (size_t ID = Count; ID > 0; --ID)
    Worklist.push_back(ID - 1);
  while (!Worklist.empty()) {
    const size_t ID = Worklist.front();
    Worklist.pop_front();
    Queued[ID] = false;
    uint16_t Uses = 0;
    uint16_t ReturnUses = 0;
    bool Memory = false;
    bool Calls = false;
    bool CallX = false;
    for (size_t E = Offsets[ID]; E < Offsets[ID + 1]; ++E) {
      Uses |= InputRegisters[Successors[E]];
      ReturnUses |= ReturnCarriers[Successors[E]];
      Memory |= ReadsMemory[Successors[E]];
      Calls |= ContainsCalls[Successors[E]];
      CallX |= ReachesCallX[Successors[E]];
    }
    const auto &Block = Program.Med.Blocks[ID];
    for (size_t Slot = Block.EndSlot; Slot > Block.StartSlot;) {
      const auto *I = Index.find(--Slot);
      if (!I)
        continue;
      if (auto Error = visit())
        return Error;
      ++DependencyVisits;
      CallInputs Callee;
      if (I->Call != CallKind::None) {
        Calls = true;
        // Uses is the live-out mask at this call. The same fixed point includes
        // CFG successors and direct callees that consume r0 as an input.
        LiveCallReturns[I->Slot] = Uses & registerBit(kReturnRegister);
        if (I->Call == CallKind::Internal && I->CallTarget &&
            ByEntry.contains(*I->CallTarget) &&
            !hasRegisteredLegacyRuntime(*I)) {
          const size_t Entry = ByEntry.at(*I->CallTarget);
          if (!MayReturnFromBlock[Entry]) {
            // A matched nonreturning call makes the continuation unreachable.
            // Its own dependencies still participate in the fixed point.
            Uses = 0;
            ReturnUses = 0;
            Memory = false;
            CallX = false;
            LiveCallReturns[I->Slot] = false;
          }
          Callee = {usedCalleeInputs(*I, Entry, InputRegisters[Entry]),
                    ReadsMemory[Entry]};
          CallX |= ReachesCallX[Entry];
        } else {
          CallX |= I->Call != CallKind::Syscall;
        }
      }
      if (I->Op == Operation::Exit)
        ReturnUses |= registerBit(kReturnRegister);
      if (I->Op == Operation::Store && I->Form == OperandForm::StoreReg &&
          I->Width == kDoubleWordBitWidth)
        StoredReturnValues[I->Slot] = ReturnUses & registerBit(I->Src);
      if (I->Call != CallKind::None) {
        ReturnUses &=
            ~((uint16_t{1} << callClobberedRegisterCount(I->Call)) - 1);
      } else if (I->Semantics.WritesDestination) {
        const bool Live = ReturnUses & registerBit(I->Dst);
        ReturnUses &= ~registerBit(I->Dst);
        if (Live && I->Width == kDoubleWordBitWidth &&
            (I->Op == Operation::Mov || I->Op == Operation::Add ||
             I->Op == Operation::Sub)) {
          if (I->Op != Operation::Mov)
            ReturnUses |= registerBit(I->Dst);
          if (I->Form == OperandForm::DstSrc)
            ReturnUses |= registerBit(I->Src);
        }
      }
      const auto Dependencies = instructionDependencies(*I, Callee);
      Uses = (Uses & ~Dependencies.Writes) | Dependencies.Reads;
      Memory |= Dependencies.Memory;
    }
    if (Uses == InputRegisters[ID] && ReturnUses == ReturnCarriers[ID] &&
        Memory == ReadsMemory[ID] && Calls == ContainsCalls[ID] &&
        CallX == ReachesCallX[ID])
      continue;
    InputRegisters[ID] = Uses;
    ReturnCarriers[ID] = ReturnUses;
    ReadsMemory[ID] = Memory;
    ContainsCalls[ID] = Calls;
    ReachesCallX[ID] = CallX;
    for (size_t E = ReverseOffsets[ID]; E < ReverseOffsets[ID + 1]; ++E)
      if (!Queued[Reverse[E]]) {
        Queued[Reverse[E]] = true;
        Worklist.push_back(Reverse[E]);
      }
  }
  return llvm::Error::success();
}

llvm::ArrayRef<RegisterValue> possibleValues(const ProvenValueSet &Values) {
  static const RegisterValue Unknown;
  return Values.unknown() ? llvm::ArrayRef<RegisterValue>(Unknown)
                          : Values.values();
}

// Each store alternative starts from the same memory. Its last consumer can
// take ownership, including the common singleton transfer. Keep the descriptor
// bytes and complete typed values in their respective join domains.
void applyStoreAlternatives(
    const MedInstruction &Store, const RegisterState &Registers,
    const ProvenValueSet &BaseValues, const ProvenValueSet &StoredValues,
    ScratchState &Scratch, const ProgramImage &Image,
    llvm::function_ref<bool(const StoredRegisterMemory &, const RegisterValue &,
                            unsigned)>
        CertifiedDisjoint = nullptr) {
  const auto Bases = possibleValues(BaseValues);
  const auto Values = possibleValues(StoredValues);
  std::optional<ScratchState> Output;
  for (const auto &Base : Bases)
    for (const auto &Value : Values) {
      const bool Last = &Base == &Bases.back() && &Value == &Values.back();
      MachineState Variant{Registers, Last ? std::move(Scratch) : Scratch};
      Variant.Registers[Store.Dst] = Base;
      if (Store.Form == OperandForm::StoreReg)
        Variant.Registers[Store.Src] = Value;
      applyTransfer(Store, Variant, Image, ScratchLoadPolicy::ProvenValues,
                    CertifiedDisjoint);
      if (Output) {
        Output->Memory.meet(Variant.Scratch.Memory);
        Output->Values.joinValues(Variant.Scratch.Values);
      } else {
        Output = std::move(Variant.Scratch);
      }
    }
  Scratch = std::move(*Output);
  Scratch.Memory.clear();
}

// Spill markers carry one must-fact, including a report-local expression ID.
// A missing marker performs the same alias invalidation as an unknown store.
void storeSpillMarker(MedInstruction Store, const ProvenValueSet &BaseValues,
                      std::optional<uint64_t> Marker,
                      StoredRegisterMemory &Spills, const ProgramImage &Image) {
  Store.Form = OperandForm::StoreReg;
  Store.Src = Store.Dst == 0 ? 1 : 0;
  const auto Bases = possibleValues(BaseValues);
  std::optional<StoredRegisterMemory> Output;
  for (const auto &Base : Bases) {
    MachineState Spill;
    Spill.Registers[Store.Dst] = Base;
    if (Marker)
      Spill.Registers[Store.Src] = {RegisterValue::Kind::Constant, *Marker, 0};
    Spill.Scratch.Values = &Base == &Bases.back() ? std::move(Spills) : Spills;
    applyTransfer(Store, Spill, Image, ScratchLoadPolicy::ProvenValues);
    if (Output)
      Output->meet(Spill.Scratch.Values);
    else
      Output = std::move(Spill.Scratch.Values);
  }
  Spills = std::move(*Output);
}

ProvenValueSet
registerResult(const MedInstruction &Instruction,
               const std::array<ProvenValueSet, kRegisterCount> &Input,
               const ProgramImage &Image, const SymbolicAddressSpace &Addresses,
               const StoredRegisterMemory *Memory = nullptr,
               bool PairwiseRanges = false) {
  std::optional<ProvenValueSet> Output;
  bool LiteralSum = Instruction.Op == Operation::Add &&
                    Instruction.Form == OperandForm::DstSrc &&
                    Instruction.Width == kDoubleWordBitWidth;
  UnsignedValueRange SumBounds{UINT64_MAX, 0};
  for (const auto &Source : possibleValues(Input[Instruction.Src]))
    for (const auto &Destination : possibleValues(Input[Instruction.Dst])) {
      RegisterState Registers{};
      Registers[Instruction.Dst] = Destination;
      Registers[Instruction.Src] = Source;
      applyRegisterTransfer(Instruction, Registers, Image, Memory,
                            PairwiseRanges);
      const ProvenValueSet Value(Registers[Instruction.Dst]);
      if (LiteralSum) {
        const auto Result = Value.singleton();
        LiteralSum = Result.ValueKind == RegisterValue::Kind::Constant;
        if (LiteralSum) {
          SumBounds.Lower = std::min(SumBounds.Lower, Result.Value);
          SumBounds.Upper = std::max(SumBounds.Upper, Result.Value);
        }
      }
      if (!Output)
        Output = Value;
      else
        Output->join(Value, &Addresses);
    }
  // A finite Cartesian sum can exceed the disjunction limit before it is
  // added to an address base. Keep an enclosure of every evaluated result,
  // including wrapping sums; any unknown or symbolic result blocks this
  // fallback. CFG joins retain their ordinary integer widening policy.
  if (Output->unknown() && LiteralSum)
    return unsignedRangeValue(SumBounds);
  return *Output;
}

void ContextFlow::addMemoryReadEffects(MemoryEffects &Effects,
                                       const MedInstruction &Instruction,
                                       const ContextState &State) const {
  const auto Base = State.Registers[Instruction.Src].singleton();
  const auto Address = effectiveAddress(Base, Instruction.Offset);
  if (Base.ValueKind != RegisterValue::Kind::Constant || !Address ||
      !Program.ExecutableImage.findRegion(
          *Address, Instruction.Width / kBitsPerByte, true))
    addMemoryAccessEffects(Effects, Instruction, State, Instruction.Src);
}

void ContextFlow::addMemoryAccessEffects(MemoryEffects &Effects,
                                         const MedInstruction &Instruction,
                                         const ContextState &State,
                                         unsigned AddressRegister) const {
  if (Instruction.Op == Operation::Store && State.CheckedIndex &&
      State.CheckedIndex->ArrayBase && State.CheckedIndex->InitializedPrefix &&
      State.CheckedIndex->HeapCursorEnvelope &&
      (State.CheckedIndex->CurrentRecord & registerBit(AddressRegister)) &&
      Instruction.Offset >= 0 && Instruction.Offset <= 48 &&
      Instruction.Width / kBitsPerByte <= 48 - uint64_t(Instruction.Offset)) {
    // The current record is A+48*i, where i<n and the checked allocation
    // covers all n records. The entire store lies inside that heap array;
    // the scalar lane may have widened its address before this effect pass.
    const uint64_t Width = Instruction.Width / kBitsPerByte;
    Effects.addWrite(unsignedRangeValue({kHeapStart + sizeof(uint64_t),
                                         CheckedHeapTop - Width}),
                     Width, Program);
    return;
  }
  auto Origins = State.Origins[AddressRegister];
  // Literal addresses and captures can replace lost origins, but an actual
  // frame coordinate must never be reinterpreted as a formal entry register.
  if (Origins.unknown() &&
      llvm::all_of(State.Registers[AddressRegister].values(),
                   [](const RegisterValue &Value) {
                     return Value.ValueKind == RegisterValue::Kind::Constant ||
                            Value.ValueKind ==
                                RegisterValue::Kind::UnsignedRange ||
                            Value.ValueKind ==
                                RegisterValue::Kind::SymbolicAddress;
                   }))
    Origins = State.Registers[AddressRegister];
  for (const auto &Origin : possibleValues(Origins)) {
    Effects.addWrite(offsetMemoryAccess(Origin, Instruction.Offset),
                     Instruction.Width / kBitsPerByte, Program,
                     CapturedAddresses.get());
  }
}

llvm::Expected<std::optional<size_t>>
ContextFlow::inputMemoryGuard(MemoryEffects Effects) {
  if (!Effects.Unknown && !Effects.WritesFrames && Effects.Writes.empty())
    return std::optional<size_t>{};
  // An unbounded write invalidates every runtime cell. All such guards
  // share one representation, independent of previously accumulated writes.
  if (Effects.Unknown) {
    Effects.WritesFrames = false;
    Effects.Writes.clear();
  }
  MemoryGuardKey Key{Effects.Unknown, Effects.WritesFrames, {}};
  auto &Writes = std::get<2>(Key);
  for (const auto &Write : Effects.Writes)
    Writes.emplace_back(Write.Address.ValueKind, Write.Address.Value,
                        Write.Address.Offset, Write.Size);
  std::sort(Writes.begin(), Writes.end());
  if (const auto It = MemoryGuardIndex.find(Key); It != MemoryGuardIndex.end())
    return std::optional<size_t>{It->second};
  const uint64_t Bytes =
      2 * sizeof(MemoryEffects) + 2 * sizeof(CallXInputMemoryGuard) +
      sizeof(decltype(MemoryGuardIndex)::value_type) + 4 * sizeof(void *) +
      Effects.Writes.capacity() * sizeof(MemoryWrite) +
      Writes.capacity() *
          sizeof(std::tuple<RegisterValue::Kind, uint64_t, int64_t, uint64_t>) +
      2 * Effects.Writes.size() * sizeof(CallXMemoryWrite);
  if (auto Error = retain(Bytes))
    return std::move(Error);
  const size_t ID = InputMemoryGuards.size();
  MemoryGuardIndex.emplace(std::move(Key), ID);
  InputMemoryGuards.push_back(std::move(Effects));
  return std::optional<size_t>{ID};
}

llvm::Expected<size_t>
ContextFlow::inputExpression(CallXInputExpression Expression) {
  ExpressionKey Key;
  switch (Expression.Kind) {
  case CallXInputExpressionKind::InputRegister:
    Key = {Expression.Kind,
           Expression.Register,
           0,
           Expression.Offset,
           Opcode::Unknown,
           {},
           {}};
    break;
  case CallXInputExpressionKind::Constant:
    Key = {Expression.Kind,
           0,
           Expression.Constant.Value,
           0,
           Opcode::Unknown,
           {},
           {}};
    break;
  case CallXInputExpressionKind::Instruction: {
    const auto &Instruction = *Index.find(Expression.InstructionSlot);
    // These unary nodes bind the value independently of its physical carrier.
    // The fixed program version gives SourceOpcode one normalized transfer;
    // a PC or register rename does not change that transfer. Loads refer only
    // to the preserved entry-memory snapshot, never to a later memory epoch.
    const bool Load = Instruction.Op == Operation::Load;
    Key = {Expression.Kind,
           *Expression.Input,
           Load ? 0
                : normalizeImmediate(Instruction.Immediate,
                                     Instruction.Semantics.Immediate),
           Load ? Instruction.Offset : 0,
           Instruction.SourceOpcode,
           {},
           {}};
    Expression.Depth = InputExpressions[*Expression.Input].Depth + 1;
    break;
  }
  case CallXInputExpressionKind::InputAlternatives:
    Key = {Expression.Kind,         0, 0, 0, Opcode::Unknown,
           Expression.Alternatives, {}};
    Expression.Depth = 1;
    for (size_t Alternative : Expression.Alternatives)
      Expression.Depth += InputExpressions[Alternative].Depth;
    break;
  }
  std::get<6>(Key) = Expression.MemoryGuard;
  if (const auto It = ExpressionIndex.find(Key); It != ExpressionIndex.end())
    return It->second;
  // Include vector growth and the index node in the same retained estimate.
  constexpr uint64_t Bytes = 2 * sizeof(CallXInputExpression) +
                             sizeof(decltype(ExpressionIndex)::value_type) +
                             4 * sizeof(void *) + 2 * sizeof(size_t);
  // Both the index and the node own their alternative leaf references.
  if (auto Error = retain(Bytes + 2 * Expression.Alternatives.capacity() *
                                      sizeof(size_t)))
    return std::move(Error);
  const size_t ID = InputExpressions.size();
  ExpressionIndex.emplace(Key, ID);
  uint16_t Registers = 0;
  uint8_t Paths = 1;
  if (Expression.Kind == CallXInputExpressionKind::InputRegister) {
    Registers = registerBit(Expression.Register);
  } else if (Expression.Input) {
    Registers = InputExpressionRegisters[*Expression.Input];
    Paths = InputExpressionPaths[*Expression.Input];
  } else if (Expression.Kind == CallXInputExpressionKind::InputAlternatives) {
    Paths = 0;
    for (size_t Alternative : Expression.Alternatives) {
      Registers |= InputExpressionRegisters[Alternative];
      Paths += InputExpressionPaths[Alternative];
    }
  }
  InputExpressionRegisters.push_back(Registers);
  InputExpressionPaths.push_back(Paths);
  InputExpressions.push_back(std::move(Expression));
  return ID;
}

llvm::Expected<std::optional<size_t>>
ContextFlow::inputUnionExpression(llvm::ArrayRef<size_t> Alternatives) {
  std::vector<size_t> Members;
  for (size_t ID : Alternatives) {
    const auto &Node = InputExpressions[ID];
    if (Node.Kind == CallXInputExpressionKind::InputAlternatives)
      Members.insert(Members.end(), Node.Alternatives.begin(),
                     Node.Alternatives.end());
    else
      Members.push_back(ID);
  }
  std::sort(Members.begin(), Members.end());
  Members.erase(std::unique(Members.begin(), Members.end()), Members.end());
  if (Members.size() == 1)
    return std::optional<size_t>{Members.front()};
  size_t Paths = 0;
  for (size_t ID : Members) {
    Paths += InputExpressionPaths[ID];
    if (Paths > kCallXContextValueAlternatives)
      return std::optional<size_t>{};
  }
  CallXInputExpression Union;
  Union.Kind = CallXInputExpressionKind::InputAlternatives;
  Union.Alternatives = std::move(Members);
  auto ID = inputExpression(std::move(Union));
  if (!ID)
    return ID.takeError();
  return std::optional<size_t>{*ID};
}

llvm::Error ContextFlow::joinCapturedStates(const FunctionContext &Owner,
                                            size_t Block, ContextState &State,
                                            const ContextState &Other) {
  const auto Join = [&](ContextState &Left,
                        const ContextState &Right) -> llvm::Error {
    // A capture defined on only one incoming path has no value on the other.
    // Keep its path-local numeric enclosure with the identity, as for its
    // conditional object fields. Incoming names from another owner do not
    // have this guarantee.
    std::vector<std::pair<RegisterValue, UnsignedValueRange>> Conditional;
    const auto Save = [&](const ContextState &Present,
                          const ContextState &Absent) {
      for (uint64_t ID : Present.DefinedCaptures) {
        if (std::binary_search(Absent.DefinedCaptures.begin(),
                               Absent.DefinedCaptures.end(), ID) ||
            CaptureDefinitions[ID].Owner != Owner.ID)
          continue;
        const RegisterValue Capture{RegisterValue::Kind::SymbolicAddress, ID,
                                    0};
        if (const auto Range = Present.Scratch.Values.valueRange(Capture))
          Conditional.emplace_back(Capture, *Range);
      }
    };
    Save(Left, Right);
    Save(Right, Left);
    if (auto Error = joinStates(Left, Right))
      return Error;
    for (const auto &[Capture, Range] : Conditional)
      Left.Scratch.Values.refineCapturedRange(Capture, Range);
    return llvm::Error::success();
  };
  if (Owner.Generic)
    return Join(State, Other);
  const auto Identity = [](const ContextState &Input, unsigned R) {
    const auto Value = Input.Registers[R].singleton();
    if (Value.ValueKind == RegisterValue::Kind::SymbolicAddress)
      return Value;
    if (Input.Nullable && (Input.Nullable->Registers & registerBit(R)) &&
        Input.Nullable->ConditionalDefinition)
      return Input.Nullable->Value;
    return RegisterValue{};
  };
  const auto CanRename = [&](const ContextState &Left,
                             const ContextState &Right, unsigned R) {
    const auto A = Identity(Left, R), B = Identity(Right, R);
    return (InputRegisters[Block] & registerBit(R)) &&
           A.ValueKind == RegisterValue::Kind::SymbolicAddress &&
           B.ValueKind == RegisterValue::Kind::SymbolicAddress &&
           A.Value != B.Value && A.Offset == B.Offset &&
           CaptureDefinitions[A.Value].Owner == Owner.ID &&
           CaptureDefinitions[B.Value].Owner == Owner.ID &&
           Left.definesCapture(A.Value) && Right.definesCapture(B.Value) &&
           !Left.definesCapture(B.Value) && !Right.definesCapture(A.Value);
  };
  bool Needed = false;
  for (unsigned R = 0; R < kRegisterCount; ++R)
    Needed |= CanRename(State, Other, R);
  if (!Needed)
    return Join(State, Other);
  // Charge the right-hand copy and the temporary typed-cell maps used during
  // identity renaming. The ordinary join charges its own conditional fields.
  const uint64_t Temporary =
      2 * (stateBytes(State) + stateBytes(Other)) +
      2 * kCallXContextValueAlternatives * sizeof(uint64_t);
  if (auto Error = retain(Temporary))
    return Error;
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Temporary; });
  ContextState Right = Other;
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    if (!CanRename(State, Right, R))
      continue;
    const auto A = Identity(State, R), B = Identity(Right, R);
    std::vector<uint64_t> Members;
    for (uint64_t ID : {A.Value, B.Value}) {
      if (const auto It = JoinedCaptureMembers.find(ID);
          It != JoinedCaptureMembers.end())
        Members.insert(Members.end(), It->second.begin(), It->second.end());
      else
        Members.push_back(ID);
    }
    llvm::sort(Members);
    Members.erase(std::unique(Members.begin(), Members.end()), Members.end());
    if (Members.size() > kCallXContextValueAlternatives)
      continue;
    auto Key = std::tuple(Owner.ID, Block, Members);
    auto It = JoinedCaptureIndex.find(Key);
    uint64_t Joined;
    if (It != JoinedCaptureIndex.end()) {
      Joined = It->second;
    } else {
      UnsignedValueRange Bounds = (*CapturedAddresses)[Members.front()];
      for (uint64_t ID : llvm::drop_begin(Members)) {
        Bounds.Lower = std::min(Bounds.Lower, (*CapturedAddresses)[ID].Lower);
        Bounds.Upper = std::max(Bounds.Upper, (*CapturedAddresses)[ID].Upper);
      }
      const uint64_t Bytes =
          2 * sizeof(UnsignedValueRange) + 2 * sizeof(CaptureDefinition) +
          sizeof(decltype(JoinedCaptureIndex)::value_type) +
          sizeof(decltype(JoinedCaptureMembers)::value_type) +
          8 * sizeof(void *) +
          (Members.capacity() + std::get<2>(Key).capacity()) * sizeof(uint64_t);
      if (auto Error = retain(Bytes))
        return Error;
      Joined = CapturedAddresses->size();
      CapturedAddresses->push_back(Bounds);
      CaptureDefinitions.push_back({Owner.ID, BlockOrder[Block]});
      JoinedCaptureIndex.emplace(std::move(Key), Joined);
      JoinedCaptureMembers.emplace(Joined, std::move(Members));
    }
    // Repeated solver visits may already carry this join identity. Do not
    // collapse a second coexisting value into an independently live name.
    if ((A.Value != Joined && State.definesCapture(Joined)) ||
        (B.Value != Joined && Right.definesCapture(Joined)))
      continue;
    renameCapturedValue(State, A.Value, Joined);
    renameCapturedValue(Right, B.Value, Joined);
  }
  // The ordinary heap-cursor join widens to a numeric enclosure so parser
  // loops converge. When both incoming words are the same freshly joined
  // allocation B, retain H<=B separately from that numeric enclosure.
  const auto LeftCursor =
      State.Scratch.Values.readValues(kHeapStart).singleton();
  const auto RightCursor =
      Right.Scratch.Values.readValues(kHeapStart).singleton();
  const bool SharedCursor =
      Options.AssumeZeroHeapWord &&
      LeftCursor.ValueKind == RegisterValue::Kind::SymbolicAddress &&
      LeftCursor == RightCursor;
  if (auto Error = Join(State, Right))
    return Error;
  if (SharedCursor && State.CompletedPrefix &&
      State.CompletedPrefix->HeapBelowArray)
    State.CompletedPrefix->HeapFence = LeftCursor;
  return llvm::Error::success();
}

llvm::Error ContextFlow::joinStates(ContextState &State,
                                    const ContextState &Other) {
  // A fresh checked heap starts with a zero cursor. Successful bump-allocator
  // paths replace that word with a cursor inside the fixed heap. Repeated
  // paths can exceed the small exact-value disjunction, but their enclosing
  // interval remains a must-fact if every incoming word has that bound.
  struct HeapCursorBounds {
    bool Zero = false;
    std::optional<UnsignedValueRange> Nonzero;
  };
  const auto HeapCursor =
      [&](const ContextState &Input) -> std::optional<HeapCursorBounds> {
    const auto &Stored = Input.Scratch.Values.readValues(kHeapStart);
    if (Stored.unknown())
      return std::nullopt;
    HeapCursorBounds Result;
    for (const auto &Value : Stored.values()) {
      const auto Range = Input.Scratch.Values.valueRange(Value);
      if (!Range || Range->Lower > Range->Upper)
        return std::nullopt;
      if (Range->Lower == 0 && Range->Upper == 0) {
        Result.Zero = true;
      } else if (Range->Lower >= kHeapStart + sizeof(uint64_t) &&
                 Range->Upper <=
                     kHeapStart + kMemoryRegionSize - sizeof(uint64_t)) {
        if (Result.Nonzero) {
          Result.Nonzero->Lower = std::min(Result.Nonzero->Lower, Range->Lower);
          Result.Nonzero->Upper = std::max(Result.Nonzero->Upper, Range->Upper);
        } else {
          Result.Nonzero = *Range;
        }
      } else {
        return std::nullopt;
      }
    }
    return Result;
  };
  std::optional<ProvenValueSet> Cursor;
  if (Options.AssumeZeroHeapWord) {
    const auto Left = HeapCursor(State);
    const auto Right = HeapCursor(Other);
    if (Left && Right) {
      std::optional<UnsignedValueRange> Nonzero = Left->Nonzero;
      if (Right->Nonzero) {
        if (Nonzero) {
          Nonzero->Lower = std::min(Nonzero->Lower, Right->Nonzero->Lower);
          Nonzero->Upper = std::max(Nonzero->Upper, Right->Nonzero->Upper);
        } else {
          Nonzero = Right->Nonzero;
        }
      }
      if (Nonzero)
        Cursor = unsignedRangeValue(*Nonzero);
      if (Left->Zero || Right->Zero) {
        if (Cursor)
          Cursor->join(RegisterValue{RegisterValue::Kind::Constant, 0});
        else
          Cursor = RegisterValue{RegisterValue::Kind::Constant, 0};
      }
    }
  }
  uint64_t Temporary =
      State.DefinedCaptures.empty() && Other.DefinedCaptures.empty()
          ? 0
          : sizeof(StoredRegisterMemory) +
                State.Scratch.Values.retainedByteEstimate() +
                Other.Scratch.Values.retainedByteEstimate() +
                2 *
                    (State.DefinedCaptures.size() +
                     Other.DefinedCaptures.size()) *
                    sizeof(uint64_t);
  for (const auto *Input : std::array<const ContextState *, 2>{&State, &Other})
    if (Input->Tagged)
      for (const auto &Case : Input->Tagged->Cases)
        Temporary += sizeof(StoredRegisterMemory) +
                     Case.Values.retainedByteEstimate() +
                     Case.BorrowCells.retainedByteEstimate() +
                     2 * Case.DefinedCaptures.size() * sizeof(uint64_t);
  if (State.Nullable || Other.Nullable ||
      State.Registers[0].singleton() ==
          RegisterValue{RegisterValue::Kind::Constant, 0, 0} ||
      Other.Registers[0].singleton() ==
          RegisterValue{RegisterValue::Kind::Constant, 0, 0})
    for (const auto *Input :
         std::array<const ContextState *, 2>{&State, &Other}) {
      Temporary += Input->Scratch.Values.retainedByteEstimate() +
                   Input->Postconditions.retainedByteEstimate();
      if (Input->Nullable)
        Temporary += Input->Nullable->retainedByteEstimate();
    }
  if (auto Error = retain(Temporary))
    return Error;
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Temporary; });
  llvm::Error Failure = llvm::Error::success();
  State.join(Other, Program, Coordinates,
             [&](const ProvenValueSet &Left, std::optional<size_t> LeftID,
                 const ProvenValueSet &Right,
                 std::optional<size_t> RightID) -> std::optional<size_t> {
               if (Failure)
                 return std::nullopt;
               const auto Bind = [&](const ProvenValueSet &Origins,
                                     std::optional<size_t> ID)
                   -> llvm::Expected<std::optional<size_t>> {
                 return ID ? llvm::Expected<std::optional<size_t>>(ID)
                           : inputOriginExpression(Origins);
               };
               auto A = Bind(Left, LeftID);
               if (!A) {
                 Failure = A.takeError();
                 return std::nullopt;
               }
               if (!*A)
                 return std::nullopt;
               auto B = Bind(Right, RightID);
               if (!B) {
                 Failure = B.takeError();
                 return std::nullopt;
               }
               if (!*B)
                 return std::nullopt;
               auto Union = inputUnionExpression({**A, **B});
               if (!Union) {
                 Failure = Union.takeError();
                 return std::nullopt;
               }
               return *Union;
             });
  if (Cursor)
    State.Scratch.Values.writeValues(kHeapStart, *Cursor);
  return Failure;
}

llvm::Expected<std::optional<size_t>>
ContextFlow::inputOriginExpression(const ProvenValueSet &Origins) {
  if (Origins.unknown() ||
      std::any_of(Origins.values().begin(), Origins.values().end(),
                  [](const auto &Origin) {
                    return Origin.ValueKind != RegisterValue::Kind::Constant &&
                           Origin.ValueKind !=
                               RegisterValue::Kind::StackAddress;
                  }))
    return std::optional<size_t>{};
  std::vector<size_t> Leaves;
  for (const auto &Origin : Origins.values()) {
    CallXInputExpression Leaf;
    if (Origin.ValueKind == RegisterValue::Kind::Constant) {
      Leaf.Kind = CallXInputExpressionKind::Constant;
      Leaf.Constant = Origin;
    } else {
      Leaf.Register = Origin.Value - 1;
      Leaf.Offset = Origin.Offset;
    }
    auto ID = inputExpression(Leaf);
    if (!ID)
      return ID.takeError();
    Leaves.push_back(*ID);
  }
  std::sort(Leaves.begin(), Leaves.end());
  Leaves.erase(std::unique(Leaves.begin(), Leaves.end()), Leaves.end());
  if (Leaves.size() == 1)
    return std::optional<size_t>{Leaves.front()};
  CallXInputExpression Expression;
  Expression.Kind = CallXInputExpressionKind::InputAlternatives;
  Expression.Alternatives = std::move(Leaves);
  auto ID = inputExpression(std::move(Expression));
  if (!ID)
    return ID.takeError();
  return std::optional<size_t>{*ID};
}

llvm::Expected<std::optional<size_t>> ContextFlow::composeReturnExpression(
    size_t Expression, const ContextState &State,
    const std::array<ProvenValueSet, kRegisterCount> &OriginEntry) {
  const size_t Depth = InputExpressions[Expression].Depth;
  const uint64_t Bytes =
      Depth * (sizeof(std::pair<size_t, bool>) + sizeof(size_t)) +
      3 * kCallXContextValueAlternatives * kCallXContextValueAlternatives *
          sizeof(size_t);
  if (auto Error = retain(Bytes))
    return std::move(Error);
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
  std::vector<std::pair<size_t, bool>> Pending;
  Pending.reserve(Depth);
  Pending.emplace_back(Expression, false);
  std::vector<size_t> Results;
  Results.reserve(InputExpressionPaths[Expression]);
  while (!Pending.empty()) {
    const auto [ID, Expanded] = Pending.back();
    Pending.pop_back();
    // Interning a substituted node can reallocate InputExpressions.
    auto Node = InputExpressions[ID];
    if (!Expanded && (Node.Input || !Node.Alternatives.empty())) {
      Pending.emplace_back(ID, true);
      if (Node.Input)
        Pending.emplace_back(*Node.Input, false);
      else
        for (auto It = Node.Alternatives.rbegin();
             It != Node.Alternatives.rend(); ++It)
          Pending.emplace_back(*It, false);
      continue;
    }
    if (auto Error = visit())
      return std::move(Error);
    if (Node.Kind == CallXInputExpressionKind::Constant) {
      Results.push_back(ID);
    } else if (Node.Kind == CallXInputExpressionKind::InputRegister) {
      if (Node.Offset == 0 && Node.Register != kFramePointerRegister &&
          State.InputExpressions[Node.Register]) {
        Results.push_back(*State.InputExpressions[Node.Register]);
        continue;
      }
      const auto Origins = substituteOrigins(
          ProvenValueSet(RegisterValue{RegisterValue::Kind::StackAddress,
                                       Node.Register + 1, Node.Offset}),
          OriginEntry, Program);
      auto Rebased = inputOriginExpression(Origins);
      if (!Rebased)
        return Rebased.takeError();
      if (!*Rebased)
        return std::optional<size_t>{};
      Results.push_back(**Rebased);
    } else if (Node.Kind == CallXInputExpressionKind::InputAlternatives) {
      const size_t First = Results.size() - Node.Alternatives.size();
      auto Union =
          inputUnionExpression(llvm::ArrayRef(Results).drop_front(First));
      if (!Union)
        return Union.takeError();
      if (!*Union)
        return std::optional<size_t>{};
      Results.resize(First);
      Results.push_back(**Union);
    } else {
      if (Index.find(Node.InstructionSlot)->Op == Operation::Load) {
        MemoryEffects Effects = State.InputWrites;
        if (Node.MemoryGuard) {
          RegisterState Entry{};
          for (unsigned R = 0; R < kRegisterCount; ++R)
            Entry[R] = OriginEntry[R].singleton();
          Effects.include(InputMemoryGuards[*Node.MemoryGuard], Entry, Program);
        }
        auto Guard = inputMemoryGuard(std::move(Effects));
        if (!Guard)
          return Guard.takeError();
        Node.MemoryGuard = *Guard;
      }
      Node.Input = Results.back();
      auto Rebased = inputExpression(std::move(Node));
      if (!Rebased)
        return Rebased.takeError();
      Results.back() = *Rebased;
    }
  }
  return std::optional<size_t>{Results.back()};
}

llvm::Error
ContextFlow::transferInputExpression(const MedInstruction &Instruction,
                                     ContextState &State) {
  if (Instruction.Op == Operation::Store) {
    addMemoryAccessEffects(State.InputWrites, Instruction, State,
                           Instruction.Dst);
    std::optional<uint64_t> Marker;
    if (Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        State.Registers[Instruction.Src].unknown() &&
        State.Origins[Instruction.Src].unknown() &&
        State.InputExpressions[Instruction.Src])
      Marker = *State.InputExpressions[Instruction.Src];
    if (!Marker && State.InputSpills.empty())
      return llvm::Error::success();
    storeSpillMarker(Instruction, State.Registers[Instruction.Dst], Marker,
                     State.InputSpills, Program.ExecutableImage);
  }
  if (!Instruction.Semantics.WritesDestination)
    return llvm::Error::success();
  if (Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth) {
    std::optional<size_t> Stored;
    const auto Addresses = substituteOrigins(
        RegisterValue{RegisterValue::Kind::StackAddress,
                      uint64_t{Instruction.Src} + 1, Instruction.Offset},
        State.Origins, Program);
    for (const auto &Address : possibleValues(Addresses)) {
      const auto Expression = State.Postconditions.readExpression(Address);
      if (!Expression || (Stored && *Stored != *Expression)) {
        Stored.reset();
        break;
      }
      Stored = Expression;
    }
    if (Stored) {
      State.InputExpressions[Instruction.Dst] = Stored;
      return llvm::Error::success();
    }
    for (const auto &Base : possibleValues(State.Registers[Instruction.Src])) {
      const auto Address = effectiveAddress(Base, Instruction.Offset);
      const auto Value =
          Address ? State.InputSpills.read(
                        *Address,
                        Base.ValueKind == RegisterValue::Kind::StackAddress
                            ? MemoryCoordinate::FrameRelative
                            : MemoryCoordinate::Absolute)
                  : RegisterValue{};
      if (Value.ValueKind != RegisterValue::Kind::Constant ||
          (Stored && *Stored != Value.Value)) {
        Stored.reset();
        break;
      }
      Stored = Value.Value;
    }
    if (Stored) {
      // The load happened before the spill. Later writes to its original
      // input cell cannot change the value already captured in this cell.
      State.InputExpressions[Instruction.Dst] = Stored;
      return llvm::Error::success();
    }
  }
  const bool Copy = Instruction.Op == Operation::Mov &&
                    Instruction.Form == OperandForm::DstSrc &&
                    Instruction.Width == kDoubleWordBitWidth;
  const bool Load = Instruction.Op == Operation::Load &&
                    Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth;
  const bool Affine =
      (Instruction.Op == Operation::Add || Instruction.Op == Operation::Sub) &&
      Instruction.Form == OperandForm::DstImm &&
      Instruction.Width == kDoubleWordBitWidth;
  // Capture the source before killing Dst, including LD r2, [r2+40].
  const unsigned Source = Load || Copy ? Instruction.Src : Instruction.Dst;
  auto Input = State.InputExpressions[Source];
  if (Copy) {
    State.InputExpressions[Instruction.Dst] = Input;
    return llvm::Error::success();
  }
  State.InputExpressions[Instruction.Dst].reset();
  if (!Load && !Affine)
    return llvm::Error::success();
  // Reuse a complete canonical origin instead of allocating another guarded
  // expression for a field already known after local stores or helper returns.
  if (Load &&
      (State.InputWrites.WritesFrames || !State.InputWrites.Writes.empty()) &&
      !loadOrigin(Instruction, State).unknown())
    return llvm::Error::success();
  if (Load) {
    // Only an immutable image read can be recovered after an unknown write.
    // An established frame address cannot later bind to the image.
    if (State.InputWrites.Unknown && !State.Registers[Source].unknown() &&
        llvm::all_of(State.Registers[Source].values(), [](RegisterValue Base) {
          return Base.ValueKind == RegisterValue::Kind::StackAddress;
        }))
      return llvm::Error::success();
    const auto Address =
        substituteOrigins(RegisterValue{RegisterValue::Kind::StackAddress,
                                        Source + 1, Instruction.Offset},
                          State.Origins, Program);
    // A guard that discards this very entry-frame cell cannot recover its
    // value from an actual caller. Local stored facts were handled above.
    if (llvm::any_of(Address.values(), [&](const auto &Value) {
          return State.InputWrites.invalidatesEntryFrame(
              Value, sizeof(uint64_t), Program);
        }))
      return llvm::Error::success();
  }
  if (!Input && Load) {
    auto Origin = inputOriginExpression(State.Origins[Source]);
    if (!Origin)
      return Origin.takeError();
    Input = *Origin;
  }
  if (!Input) {
    const auto Value = State.Registers[Source].singleton();
    if (!Load || Value.ValueKind != RegisterValue::Kind::Constant)
      return llvm::Error::success();
    CallXInputExpression Constant;
    Constant.Kind = CallXInputExpressionKind::Constant;
    Constant.Constant = Value;
    auto ID = inputExpression(Constant);
    if (!ID)
      return ID.takeError();
    Input = *ID;
  }
  CallXInputExpression Step;
  Step.Kind = CallXInputExpressionKind::Instruction;
  Step.Input = Input;
  Step.InstructionSlot = Instruction.Slot;
  if (Load) {
    auto Guard = inputMemoryGuard(State.InputWrites);
    if (!Guard)
      return Guard.takeError();
    Step.MemoryGuard = *Guard;
  }
  auto ID = inputExpression(Step);
  if (!ID)
    return ID.takeError();
  State.InputExpressions[Instruction.Dst] = *ID;
  return llvm::Error::success();
}

ProvenValueSet
ContextFlow::loadTypedValue(const MedInstruction &Instruction,
                            const ProvenValueSet &Bases,
                            const StoredRegisterMemory &Memory) const {
  std::optional<ProvenValueSet> Output;
  for (const auto &Base : possibleValues(Bases)) {
    const auto Address = memoryAddress(Base, Instruction.Offset);
    const auto Stored =
        Address ? Memory.loadValues(*Address, Instruction.Width / kBitsPerByte)
                : ProvenValueSet{};
    for (const auto &Value : possibleValues(Stored)) {
      StoredRegisterMemory Cell;
      Cell.setCoordinates(Coordinates);
      if (Address && !Stored.unknown())
        Cell.writeValues(*Address, Value, Instruction.Width / kBitsPerByte);
      RegisterState Registers{};
      Registers[Instruction.Src] = Base;
      applyRegisterTransfer(Instruction, Registers, Program.ExecutableImage,
                            &Cell);
      const ProvenValueSet Loaded(Registers[Instruction.Dst]);
      if (!Output)
        Output = Loaded;
      else
        Output->join(Loaded);
    }
  }
  return *Output;
}

ProvenValueSet ContextFlow::loadOrigin(const MedInstruction &Instruction,
                                       const ContextState &State) const {
  auto Origin = loadTypedValue(Instruction, State.Registers[Instruction.Src],
                               State.OriginScratch.Values);
  if (!Origin.unknown())
    return Origin;
  RegisterState Entry{};
  Entry[0] = State.Origins[Instruction.Src].singleton();
  return State.Postconditions.read(
      substituteOrigin(
          {RegisterValue::Kind::StackAddress, 1, Instruction.Offset}, Entry,
          Program),
      Instruction.Width / kBitsPerByte);
}

void ContextFlow::transferTaggedMemory(const MedInstruction &Instruction,
                                       ContextState &State) {
  if (!State.Tagged)
    return;
  if (Instruction.Call != CallKind::None) {
    // A fresh call can install its own result below. Retaining an older
    // partition across arbitrary calls or memory copies requires a separate
    // complete effect/identity proof.
    State.Tagged.reset();
    return;
  }
  auto &Tagged = *State.Tagged;
  if (Instruction.Op == Operation::Store) {
    StoredRegisterMemory Tag;
    Tag.setCoordinates(Coordinates);
    Tag.writeValues(Tagged.Address,
                    RegisterValue{RegisterValue::Kind::Constant, 0, 0},
                    Tagged.Width);
    for (const auto &Base : possibleValues(State.Registers[Instruction.Dst])) {
      const auto Address = memoryAddress(Base, Instruction.Offset);
      if (!Address) {
        State.Tagged.reset();
        return;
      }
      Tag.invalidate(*Address, Instruction.Width / kBitsPerByte);
      if (Tag.empty()) {
        State.Tagged.reset();
        return;
      }
      for (auto &Case : Tagged.Cases)
        Case.Values.invalidate(*Address, Instruction.Width / kBitsPerByte);
      for (auto &Case : Tagged.Cases)
        Case.BorrowCells.invalidate(*Address, Instruction.Width / kBitsPerByte);
    }
    RegisterState Entry{};
    Entry[0] = State.Origins[Instruction.Dst].singleton();
    const auto Origin = substituteOrigin(
        {RegisterValue::Kind::StackAddress, 1, Instruction.Offset}, Entry,
        Program);
    for (auto &Case : Tagged.Cases)
      Case.Postconditions.store(Origin, Instruction.Width / kBitsPerByte, {},
                                &Program, CapturedAddresses.get());
  }
  if (!Instruction.Semantics.WritesDestination)
    return;
  const bool Copy = Instruction.Op == Operation::Mov &&
                    Instruction.Form == OperandForm::DstSrc &&
                    Instruction.Width == kDoubleWordBitWidth &&
                    (Tagged.Registers & registerBit(Instruction.Src));
  const bool Load = Instruction.Op == Operation::Load &&
                    Instruction.Width / kBitsPerByte == Tagged.Width &&
                    memoryAddress(State.Registers[Instruction.Src].singleton(),
                                  Instruction.Offset) == Tagged.Address;
  Tagged.Registers &= ~registerBit(Instruction.Dst);
  if (Copy || Load)
    Tagged.Registers |= registerBit(Instruction.Dst);
}

// Follow the immediately guarded stack loads while their values are copied
// to a caller-observed tag. A changed address base, an intervening call or a
// second conditional edge ends this local use-def proof.
llvm::Expected<std::optional<std::pair<RegisterValue, unsigned>>>
ContextFlow::forwardedTagLoad(
    size_t Successor, const ContextState &State,
    llvm::ArrayRef<std::pair<RegisterValue, unsigned>> Loads,
    const RegisterValue &Tag, unsigned Width) {
  std::array<std::optional<RegisterValue>, kRegisterCount> Sources;
  uint16_t Changed = 0;
  for (size_t Slot = Successor; const auto *I = Index.find(Slot);) {
    if (auto Error = visit())
      return std::move(Error);
    if (I->Call != CallKind::None)
      break;
    if (I->Form == OperandForm::StoreReg && I->Width / kBitsPerByte == Width &&
        Sources[I->Src] && !(Changed & registerBit(I->Dst)) &&
        memoryAddress(State.Registers[I->Dst].singleton(), I->Offset) == Tag)
      return std::optional(std::pair{*Sources[I->Src], Width});
    if (I->Semantics.WritesDestination) {
      std::optional<RegisterValue> Source;
      if (Slot - Successor < Loads.size() &&
          Loads[Slot - Successor].second == Width)
        Source = Loads[Slot - Successor].first;
      else if (I->Op == Operation::Mov && I->Form == OperandForm::DstSrc &&
               I->Width == kDoubleWordBitWidth)
        Source = Sources[I->Src];
      Sources[I->Dst] = Source;
      Changed |= registerBit(I->Dst);
    }
    if (I->Semantics.Terminator == TerminatorKind::Jump && I->BranchTarget &&
        *I->BranchTarget > Slot)
      Slot = *I->BranchTarget;
    else if (I->Semantics.Terminator == TerminatorKind::None)
      Slot += I->SlotWidth;
    else
      break;
    if (Slot - Successor >= Loads.size() &&
        llvm::none_of(Sources,
                      [](const auto &Cell) { return Cell.has_value(); }))
      break;
  }
  return std::optional<std::pair<RegisterValue, unsigned>>{};
}

llvm::Expected<bool> ContextFlow::refineTaggedBranch(
    const FunctionContext &Context, const MedBlock &Block, size_t Successor,
    ContextState &State, std::optional<RegisterValue> WatchedTag,
    unsigned WatchedWidth) {
  const auto *Last = Index.find(Block.EndSlot - 1);
  if (!Last || !State.Tagged ||
      Last->Semantics.Terminator != TerminatorKind::ConditionalJump)
    return true;
  auto &Tagged = *State.Tagged;
  const uint16_t Read =
      registerBit(Last->Dst) |
      (Last->Semantics.Source == OperandSourceKind::SourceRegister
           ? registerBit(Last->Src)
           : 0);
  const bool TestsTag = Read & Tagged.Registers;
  std::array<std::optional<RegisterValue>, kRegisterCount> Fields;
  if (!TestsTag) {
    // A sibling field can exclude a return case even when the caller never
    // loads its tag. Bind only full-word loads in the same memory epoch.
    auto Cells = unchangedLoadedCells(Block, Read, State);
    if (!Cells)
      return Cells.takeError();
    Fields = std::move(*Cells);
    if (llvm::none_of(Fields,
                      [](const auto &Cell) { return Cell.has_value(); }))
      return true;
  }
  const size_t PreviousCases = Tagged.Cases.size();
  ContextState Probe;
  Probe.Registers = State.Registers;
  llvm::erase_if(Tagged.Cases, [&](const auto &Case) {
    bool HasCaseOperand = TestsTag;
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      if (Tagged.Registers & registerBit(R)) {
        Probe.Registers[R] = Case.Tags;
      } else if (Fields[R]) {
        const auto &Value = Case.Values.readValues(*Fields[R]);
        Probe.Registers[R] = Value.unknown() ? State.Registers[R] : Value;
        HasCaseOperand |= !Value.unknown();
      }
    }
    if (!HasCaseOperand)
      return false;
    const auto Selected = knownBranchSuccessor(Last, Probe);
    return Selected && *Selected != Successor;
  });
  if (!TestsTag && Tagged.Cases.size() == PreviousCases)
    return true;
  if (Tagged.Cases.empty())
    return false;
  std::erase_if(State.DefinedCaptures, [&](uint64_t Capture) {
    return std::binary_search(Tagged.ConditionalCaptures.begin(),
                              Tagged.ConditionalCaptures.end(), Capture) &&
           llvm::none_of(Tagged.Cases, [&](const auto &Case) {
             return std::binary_search(Case.DefinedCaptures.begin(),
                                       Case.DefinedCaptures.end(), Capture);
           });
  });
  const auto &First = Tagged.Cases.front();
  const uint64_t Temporary = sizeof(TaggedMemoryCase) +
                             2 * First.Tags.allocatedBytes() +
                             First.Values.retainedByteEstimate() +
                             First.Postconditions.retainedByteEstimate();
  if (auto Error = retain(Temporary))
    return std::move(Error);
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Temporary; });
  TaggedMemoryCase Facts{First.Tags,           First.Values,
                         First.Postconditions, First.BorrowArraySource,
                         First.BorrowCells,    {}};
  ProvenValueSet Tags = Facts.Tags;
  for (const auto &Case : llvm::drop_begin(Tagged.Cases)) {
    Facts.Values.joinValues(Case.Values);
    Facts.Postconditions.meet(Case.Postconditions);
    meetTaggedBorrowCells(Facts, Case);
    Tags.join(Case.Tags);
  }
  llvm::SmallVector<std::pair<RegisterValue, unsigned>, 4> GuardedLoads;
  if (State.CompletedPrefix && Tagged.Cases.size() == 1) {
    for (size_t Slot = Successor; Slot < Successor + 4; ++Slot) {
      const auto *Load = Index.find(Slot);
      if (!Load || Load->Op != Operation::Load ||
          Load->Src != kFramePointerRegister)
        break;
      const auto Address = memoryAddress(
          State.Registers[kFramePointerRegister].singleton(), Load->Offset);
      if (!Address)
        break;
      GuardedLoads.emplace_back(*Address, Load->Width / kBitsPerByte);
    }
  }
  std::optional<std::pair<RegisterValue, unsigned>> ForwardedLoad;
  if (WatchedTag && !GuardedLoads.empty()) {
    auto Source = forwardedTagLoad(Successor, State, GuardedLoads, *WatchedTag,
                                   WatchedWidth);
    if (!Source)
      return Source.takeError();
    ForwardedLoad = *Source;
  }
  restoreTaggedValues(Facts.Values, GuardedLoads, State.Scratch.Values,
                      State.OriginScratch.Values, ForwardedLoad);
  uint16_t UnknownLoaded = 0;
  for (unsigned R = 0; R < kFramePointerRegister; ++R)
    if (State.Registers[R].unknown())
      UnknownLoaded |= registerBit(R);
  if (UnknownLoaded) {
    auto Cells = unchangedLoadedCells(Block, UnknownLoaded, State);
    if (!Cells)
      return Cells.takeError();
    for (unsigned R = 0; R < kFramePointerRegister; ++R)
      if ((*Cells)[R]) {
        const auto Values = State.Scratch.Values.readValues(*(*Cells)[R]);
        if (!Values.unknown())
          State.Registers[R] = Values;
      }
  }
  if (State.CompletedPrefix &&
      Facts.BorrowArraySource == State.CompletedPrefix->ArraySource) {
    State.CompletedPrefix->Cells.refineCapturedRanges(Facts.BorrowCells);
    State.CompletedPrefix->Cells.includeCells(
        Facts.BorrowCells, [](const RegisterValue &) { return true; });
  }
  if (State.CompletedPrefix && State.CompletedPrefix->HeapBelowArray &&
      !State.CompletedPrefix->HeapFence) {
    const auto Cursor = State.Scratch.Values.readValues(kHeapStart).singleton();
    const auto Range = State.Scratch.Values.valueRange(Cursor);
    if (Cursor.ValueKind == RegisterValue::Kind::SymbolicAddress && Range &&
        Range->Lower >= kHeapStart + sizeof(uint64_t) &&
        Range->Upper <= CheckedHeapTop)
      State.CompletedPrefix->HeapFence = Cursor;
  }
  std::array<ProvenValueSet, kRegisterCount> Identity;
  const auto Inputs = symbolicInputs();
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    Identity[R] = Inputs[R];
    if (Tagged.Registers & registerBit(R)) {
      State.Registers[R] = Tags;
      State.Origins[R] = Tags;
    }
  }
  State.Postconditions.include(Facts.Postconditions, Identity, Program);
  uint16_t LoadedRegisters = 0;
  for (unsigned R = 0; R < kRegisterCount; ++R)
    if (State.CompletedPrefix || State.Registers[R].unknown() ||
        State.Registers[R].values().size() > 1)
      LoadedRegisters |= registerBit(R);
  if (LoadedRegisters) {
    auto Cells = unchangedLoadedCells(Block, LoadedRegisters, State);
    if (!Cells)
      return Cells.takeError();
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      if (!(*Cells)[R])
        continue;
      // The load happened before the tag comparison. The selected case may
      // restore a typed pointer marker for its unchanged source cell;
      // carry that property to the already loaded register as well.
      if (State.CompletedPrefix) {
        const auto Marker =
            State.CompletedPrefix->Cells.readValues(*(*Cells)[R]).singleton();
        if (isInitializedRecordMarker(Marker))
          State.CompletedPrefix->InitializedRecordRegisters |= registerBit(R);
        if (Marker.ValueKind == RegisterValue::Kind::Constant &&
            Marker.Value == 8) {
          State.CompletedPrefix->BoundedAllocationRegisters |= registerBit(R);
          if (Marker.Offset > 0) {
            const auto Capture = static_cast<uint64_t>(Marker.Offset);
            if (State.CompletedPrefix->BoundedBelowSavedCapture != Capture) {
              State.CompletedPrefix->BoundedBelowSavedRegisters = 0;
              State.CompletedPrefix->BoundedBelowSavedCapture = Capture;
            }
            State.CompletedPrefix->BoundedBelowSavedRegisters |= registerBit(R);
          }
        }
      }
      const auto &Value = State.Scratch.Values.readValues(*(*Cells)[R]);
      if (State.CompletedPrefix &&
          (Value.unknown() ||
           Value.singleton().ValueKind == RegisterValue::Kind::UnsignedRange)) {
        if (auto Bases =
                State.CompletedPrefix->recordObjectBasesAt(*(*Cells)[R])) {
          State.CompletedPrefix->BoundedAllocationRegisters |= registerBit(R);
          State.Registers[R] = *Bases;
          State.Origins[R] = *Bases;
          State.InputExpressions[R].reset();
          continue;
        }
      }
      if (!Value.unknown() && Value != State.Registers[R]) {
        State.Registers[R] = Value;
        // The old origin joined the unselected payloads as well. Rebuild its
        // literal/capture or frame-relative origin from this selected value.
        State.Origins[R] = {};
      } else if (Context.Generic && Value.unknown()) {
        // The payload may still be a deferred entry-memory read. Refine its
        // already loaded carrier with the selected case's rebound expression,
        // using the same unchanged-load/epoch proof as concrete payloads.
        llvm::Error Failure = llvm::Error::success();
        Facts.Postconditions.visitValues([&](const RegisterValue &Origin,
                                             const ProvenValueSet &,
                                             std::optional<size_t> Expression) {
          if (Failure || !Expression)
            return;
          if (auto Error = visit()) {
            Failure = std::move(Error);
            return;
          }
          const auto Address = memoryAddress(
              substituteOrigins(Origin, Context.Input.Registers, Program)
                  .singleton());
          if (Address == (*Cells)[R]) {
            State.InputExpressions[R] = Expression;
            State.Origins[R] = {};
          }
        });
        if (Failure)
          return std::move(Failure);
      }
    }
  }
  if (Tagged.Cases.size() == 1)
    State.Tagged.reset();
  return true;
}

void ContextFlow::transferValues(const MedInstruction &Instruction,
                                 ContextState &State, bool PairwiseRanges,
                                 const CompletedArrayPrefix *CopyCertificate) {
  std::optional<UnsignedValueRange> CompletedRecordFieldBound;
  RegisterValue CompletedLoadMarker;
  std::optional<ProvenValueSet> RecordPointerWitnesses;
  bool LoadsCompletedFirstBox = false;
  bool LoadsCompletedSecondBox = false;
  if (State.CompletedPrefix && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth) {
    const auto &Prefix = *State.CompletedPrefix;
    CompletedLoadMarker = commonCompletedCellMarker(
        State.Registers[Instruction.Src], Instruction.Offset, Prefix.Cells);
    if (const auto Address = memoryAddress(
            State.Registers[Instruction.Src].singleton(), Instruction.Offset))
      RecordPointerWitnesses = Prefix.recordObjectBasesAt(*Address);
    const bool CurrentRecord =
        Prefix.isNonemptyArrayBase(
            State.Registers[Instruction.Src].singleton()) ||
        (Prefix.NonemptyOriginalCount &&
         (Prefix.ArrayRegisters & registerBit(Instruction.Src))) ||
        (Prefix.NextRecordRegisters & registerBit(Instruction.Src)) ||
        (Prefix.InitializedRecordRegisters & registerBit(Instruction.Src)) ||
        (Prefix.Iterator && (Prefix.Iterator->CurrentRecordRegisters &
                             registerBit(Instruction.Src)));
    const bool NextRecord =
        Prefix.NextRecordRegisters & registerBit(Instruction.Src);
    // The guarded old cursor can also read the following record at +48.
    // Its role is independent of the descriptor, which code may overwrite.
    if (CompletedLoadMarker ==
        RegisterValue{RegisterValue::Kind::Constant, 9, 0}) {
      LoadsCompletedFirstBox = true;
      CompletedRecordFieldBound = UnsignedValueRange{
          kHeapStart + sizeof(uint64_t), CheckedHeapTop - 32};
    } else if (CompletedLoadMarker ==
               RegisterValue{RegisterValue::Kind::Constant, 10, 0}) {
      LoadsCompletedSecondBox = true;
      CompletedRecordFieldBound = UnsignedValueRange{
          kHeapStart + sizeof(uint64_t), CheckedHeapTop - 72};
    } else if (CurrentRecord && Instruction.Offset == 0 &&
               Prefix.KeyPointerFields) {
      CompletedRecordFieldBound = UnsignedValueRange{
          kInputStart + firstAccountOffset() +
              getAccountFieldInfo(AccountABI::V1, AccountField::Key)->Offset,
          kInputStart + kMemoryRegionSize - kPubkeyByteCount};
    } else if ((CurrentRecord && Instruction.Offset == 8) ||
               (NextRecord && Instruction.Offset == 56)) {
      LoadsCompletedFirstBox = true;
      CompletedRecordFieldBound = UnsignedValueRange{
          kHeapStart + sizeof(uint64_t), CheckedHeapTop - 32};
    } else if ((CurrentRecord && Instruction.Offset == 16) ||
               (NextRecord && Instruction.Offset == 64)) {
      LoadsCompletedSecondBox = true;
      CompletedRecordFieldBound = UnsignedValueRange{
          kHeapStart + sizeof(uint64_t), CheckedHeapTop - 72};
    } else if ((CurrentRecord && Instruction.Offset == 24) ||
               (NextRecord && Instruction.Offset == 72))
      CompletedRecordFieldBound = UnsignedValueRange{
          kInputStart, kInputStart + kMemoryRegionSize - sizeof(uint64_t)};
  }
  if (State.CompletedPrefix && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kBitsPerByte) {
    const auto &Prefix = *State.CompletedPrefix;
    const bool CurrentRecord =
        Prefix.isNonemptyArrayBase(
            State.Registers[Instruction.Src].singleton()) ||
        (Prefix.NonemptyOriginalCount &&
         (Prefix.ArrayRegisters & registerBit(Instruction.Src))) ||
        (Prefix.NextRecordRegisters & registerBit(Instruction.Src)) ||
        (Prefix.InitializedRecordRegisters & registerBit(Instruction.Src)) ||
        (Prefix.Iterator && (Prefix.Iterator->CurrentRecordRegisters &
                             registerBit(Instruction.Src)));
    const int64_t RecordOffset =
        (Prefix.NextRecordRegisters & registerBit(Instruction.Src)) &&
                Instruction.Offset >= 88
            ? Instruction.Offset - 48
            : Instruction.Offset;
    if (CurrentRecord && RecordOffset >= 40 && RecordOffset <= 42 &&
        (Prefix.BooleanFields & (uint16_t{1} << (RecordOffset - 40))))
      CompletedRecordFieldBound = UnsignedValueRange{0, 1};
  }
  const auto SeedEmptyPrefix = [&] {
    if (!State.ValidatedInputEmpty || !State.ValidatedInputLayoutIntact ||
        !State.ValidatedInputCountWordIntact || State.CompletedPrefix ||
        Program.RuntimeAccountABI != AccountABI::V1)
      return;
    const auto Frame = State.Registers[kFramePointerRegister].singleton();
    const auto ArrayCell = memoryAddress(Frame, -24);
    const auto CountCell = memoryAddress(Frame, -16);
    if (!ArrayCell || !CountCell ||
        State.Scratch.Values.readValues(*ArrayCell).singleton() !=
            RegisterValue{RegisterValue::Kind::Constant, firstAccountOffset(),
                          0} ||
        State.Scratch.Values.readValues(*CountCell).singleton() !=
            RegisterValue{RegisterValue::Kind::Constant, 0, 0})
      return;
    CompletedArrayPrefix Complete;
    Complete.Cells.setCoordinates(Coordinates);
    Complete.ArraySource = *ArrayCell;
    Complete.BoxFields = AllBoxFields; // Empty prefix.
    Complete.KeyPointerFields = true;
    Complete.BooleanFields = AllRecordBooleanFields;
    Complete.HeapBelowArray = true; // Conditional on n>0.
    Complete.Cells.writeValues(
        *ArrayCell, RegisterValue{RegisterValue::Kind::Constant, 1, 0});
    Complete.Cells.writeValues(
        *CountCell, RegisterValue{RegisterValue::Kind::Constant, 2, 0});
    State.CompletedPrefix = std::move(Complete);
  };
  if (Instruction.Call != CallKind::None && State.CompletedPrefix) {
    if (Instruction.Call == CallKind::Syscall && Instruction.Syscall &&
        preservesCallerMemory(Instruction.Syscall->ID)) {
      const uint16_t Clobbered =
          (uint16_t{1} << callClobberedRegisterCount(Instruction.Call)) - 1;
      State.CompletedPrefix->forgetRegisters(Clobbered);
    } else {
      State.CompletedPrefix.reset();
    }
  }
  if (State.CompletedPrefix) {
    auto &Complete = *State.CompletedPrefix;
    const uint16_t Dst = registerBit(Instruction.Dst);
    const uint16_t Src = registerBit(Instruction.Src);
    if (Complete.Allocation && Instruction.Semantics.WritesDestination) {
      const uint16_t RequestBefore = Complete.Allocation->RequestCarriers;
      Complete.Allocation->RequestCarriers &= ~Dst;
      if (Instruction.Op == Operation::Mov &&
          Instruction.Form == OperandForm::DstSrc &&
          Instruction.Width == kDoubleWordBitWidth && (RequestBefore & Src))
        Complete.Allocation->RequestCarriers |= Dst;
    }
    const bool StoresArray = Instruction.Op == Operation::Store &&
                             Instruction.Form == OperandForm::StoreReg &&
                             Instruction.Width == kDoubleWordBitWidth &&
                             (Complete.ArrayRegisters & Src);
    const bool StoresCount = Instruction.Op == Operation::Store &&
                             Instruction.Form == OperandForm::StoreReg &&
                             Instruction.Width == kDoubleWordBitWidth &&
                             (Complete.CountRegisters & Src);
    const bool StoresSecondBoxBorrow =
        Instruction.Op == Operation::Store &&
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (Complete.SecondBoxBorrowRegisters & Src);
    const bool StoresFirstBox = Instruction.Op == Operation::Store &&
                                Instruction.Form == OperandForm::StoreReg &&
                                Instruction.Width == kDoubleWordBitWidth &&
                                (Complete.FirstBoxRegisters & Src);
    const bool StoresSecondBox = Instruction.Op == Operation::Store &&
                                 Instruction.Form == OperandForm::StoreReg &&
                                 Instruction.Width == kDoubleWordBitWidth &&
                                 (Complete.SecondBoxRegisters & Src);
    const bool StoresInitializedRecord =
        Instruction.Op == Operation::Store &&
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (Complete.isNonemptyArrayBase(
             State.Registers[Instruction.Src].singleton()) ||
         (Complete.NonemptyOriginalCount && (Complete.ArrayRegisters & Src)) ||
         (Complete.NextRecordRegisters & Src) ||
         (Complete.InitializedRecordRegisters & Src) ||
         (Complete.Iterator &&
          (Complete.Iterator->CurrentRecordRegisters & Src)));
    const bool StoresBoundedAllocation =
        Instruction.Op == Operation::Store &&
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        ((Complete.BoundedAllocationRegisters & Src) ||
         Complete.writeInsideAllocation(State.Registers[Instruction.Src], 0,
                                        kBoundedAllocationBytes));
    const auto HeadPointer = State.Registers[Instruction.Src].singleton();
    const bool StoresRecordHeadPointer =
        StoresBoundedAllocation && isRecordHeadPointerWitness(HeadPointer) &&
        Complete.Cells.readValues(HeadPointer).singleton() ==
            RegisterValue{RegisterValue::Kind::Constant, 11, 1};
    const auto StoredRecordField =
        StoresBoundedAllocation && !StoresRecordHeadPointer
            ? Complete.forwardedRecordField(State.Registers[Instruction.Src])
            : std::nullopt;
    std::optional<uint64_t> BoundedBelowSaved;
    if (StoresBoundedAllocation && (Complete.BoundedBelowSavedRegisters & Src))
      BoundedBelowSaved = Complete.BoundedBelowSavedCapture;
    if (StoresBoundedAllocation && !BoundedBelowSaved &&
        Complete.writeInsideCurrentAllocation(State.Registers[Instruction.Src],
                                              0, kBoundedAllocationBytes))
      for (const auto &Saved : Complete.SavedAllocations) {
        const RegisterValue Old{RegisterValue::Kind::SymbolicAddress,
                                Saved.Capture, Saved.BaseOffset};
        if (Saved.Capture <= INT64_MAX &&
            Complete.savedCellAboveCurrentAllocation(Old, sizeof(uint64_t))) {
          BoundedBelowSaved = Saved.Capture;
          break;
        }
      }
    const bool CurrentBump = Complete.writeInsideCurrentAllocation(
        State.Registers[Instruction.Src], 0, kBoundedAllocationBytes);
    if (StoresBoundedAllocation && !BoundedBelowSaved &&
        State.Registers[Instruction.Src].values().size() > 1 &&
        Complete.SavedAllocations.size() > 1)
      BoundedBelowSaved = Complete.savedBoundAboveWrite(
          State.Registers[Instruction.Src], kBoundedAllocationBytes);
    if (StoresBoundedAllocation && BoundedBelowSaved &&
        Complete.SavedAllocations.size() > 1 &&
        Complete.writeInsideAllocation(State.Registers[Instruction.Src], 0,
                                       kBoundedAllocationBytes)) {
      const auto Bearing =
          Complete.pointerBearingAllocations(State.Scratch.Values);
      std::vector<uint64_t> Candidates;
      uint64_t BestBytes = 0;
      for (size_t I = 0; I < Complete.SavedAllocations.size(); ++I) {
        const auto &Saved = Complete.SavedAllocations[I];
        const RegisterValue Old{RegisterValue::Kind::SymbolicAddress,
                                Saved.Capture, Saved.BaseOffset};
        if (!std::binary_search(Bearing.begin(), Bearing.end(),
                                std::pair{Saved.Capture, Saved.BaseOffset}) ||
            !(CurrentBump && Complete.savedCellAboveCurrentAllocation(
                                 Old, sizeof(uint64_t))) &&
                !Complete.writeInLaterAllocation(
                    State.Registers[Instruction.Src], 0,
                    kBoundedAllocationBytes, Old, sizeof(uint64_t)))
          continue;
        if ((I == 0 ||
             Complete.SavedAllocations[I - 1].Capture != Saved.Capture) &&
            (I + 1 == Complete.SavedAllocations.size() ||
             Complete.SavedAllocations[I + 1].Capture != Saved.Capture))
          Candidates.push_back(Saved.Capture);
        if (Saved.MinimumBytes > BestBytes) {
          BestBytes = Saved.MinimumBytes;
          BoundedBelowSaved = Saved.Capture;
        }
      }
      // The new bump is below every earlier saved allocation. Encode the
      // lowest pointer-bearing saved allocation when the recorded ordering
      // proves that single bound also separates writes from all the others.
      for (uint64_t Candidate : Candidates)
        if (llvm::all_of(Candidates, [&](uint64_t Other) {
              return Other == Candidate ||
                     Complete.savedAllocationBelow(Candidate, Other);
            })) {
          BoundedBelowSaved = Candidate;
          break;
        }
      // A single current pointer may have several valid older bounds. When
      // unrelated branch-local objects prevent one bound from dominating all
      // pointer-bearing allocations, prefer the bound whose checked order
      // protects the most initialized-record cells that are still live.
      llvm::SmallVector<uint64_t, 8> RecordCaptures;
      Complete.Cells.visitScalarCells([&](const RegisterValue &Cell,
                                          unsigned CellWidth,
                                          const ProvenValueSet &Value) {
        if (CellWidth == sizeof(uint64_t) &&
            Cell.ValueKind == RegisterValue::Kind::SymbolicAddress &&
            isInitializedRecordMarker(Value.singleton()) &&
            Complete.cellInSavedAllocation(Cell.Value, Cell, CellWidth))
          RecordCaptures.push_back(Cell.Value);
      });
      llvm::sort(RecordCaptures);
      RecordCaptures.erase(
          std::unique(RecordCaptures.begin(), RecordCaptures.end()),
          RecordCaptures.end());
      const auto ProtectedRecords = [&](uint64_t Bound) {
        return llvm::count_if(RecordCaptures, [&](uint64_t Record) {
          return Record == Bound ||
                 Complete.savedAllocationBelow(Bound, Record);
        });
      };
      size_t BestProtected = ProtectedRecords(*BoundedBelowSaved);
      for (uint64_t Candidate : Candidates) {
        const size_t Protected = ProtectedRecords(Candidate);
        if (Protected > BestProtected ||
            (!RecordCaptures.empty() && Candidate == RecordCaptures.back() &&
             Protected != 0)) {
          BoundedBelowSaved = Candidate;
          BestProtected = Protected;
        }
      }
    }
    const auto Width = Instruction.Width / kBitsPerByte;
    const bool BorrowWordWrite = Instruction.Op == Operation::Store &&
                                 Instruction.Offset >= 0 &&
                                 (Complete.SecondBoxBorrowRegisters & Dst) &&
                                 uint64_t(Instruction.Offset) <= 24 &&
                                 Width <= 24 - uint64_t(Instruction.Offset);
    const bool BoxWrite =
        Instruction.Op == Operation::Store && Instruction.Offset >= 0 &&
        (Complete.writeInsideCheckedFirstBox(Instruction.Dst,
                                             Instruction.Offset, Width) ||
         ((Complete.SecondBoxRegisters & Dst) &&
          uint64_t(Instruction.Offset) <= 40 &&
          Width <= 40 - uint64_t(Instruction.Offset)) ||
         BorrowWordWrite);
    if (Instruction.Op == Operation::Store) {
      const bool BoundedAllocationWrite =
          (Complete.BoundedAllocationRegisters & Dst) &&
          Instruction.Offset >= 0 &&
          uint64_t(Instruction.Offset) <= kBoundedAllocationBytes &&
          Width <= kBoundedAllocationBytes - uint64_t(Instruction.Offset);
      const bool InsideAllocation =
          Complete.writeInsideAllocation(State.Registers[Instruction.Dst],
                                         Instruction.Offset, Width) ||
          BoundedAllocationWrite;
      const bool BeforeArray = Complete.writeBeforeArray(
          State.Registers[Instruction.Dst], Instruction.Offset, Width,
          State.Scratch.Values, CheckedHeapTop);

      // The checked nonempty array starts at or above heap_start+8. A store
      // confined to the heap cursor word cannot overwrite its records. The
      // store may change the cursor, so the separate HeapBelowArray relation
      // is still invalidated below unless the write is a matched allocation.
      const auto &Bases = State.Registers[Instruction.Dst];
      const bool HeapWordBeforeArray =
          Complete.HeapBelowArray && !Bases.unknown() &&
          !Bases.values().empty() && Width != 0 &&
          llvm::all_of(Bases.values(), [&](const RegisterValue &Base) {
            if (Base.ValueKind != RegisterValue::Kind::Constant)
              return false;
            const WideInt Start = static_cast<WideInt>(Base.Value) +
                                  Base.Offset + Instruction.Offset;
            return Start >= kHeapStart &&
                   Start + Width <= kHeapStart + sizeof(uint64_t);
          });
      if (InsideAllocation || BeforeArray || HeapWordBeforeArray)
        // The safety proof used the caller's path-local capture ranges. Give
        // the separate marker memory those same bounds before invalidating
        // its cells, so a fresh heap write does not erase stack markers.
        Complete.Cells.refineCapturedRanges(State.Scratch.Values);
      if (Complete.HeapBelowArray && !BoxWrite && !InsideAllocation &&
          mayWriteWindow(State.Registers[Instruction.Dst], Instruction.Offset,
                         Width, State.Scratch.Values, kHeapStart,
                         kHeapStart + sizeof(uint64_t))) {
        Complete.HeapBelowArray = false;
        Complete.HeapFence.reset();
      }
      if (Complete.BoxFields) {
        if (BoxWrite) {
          if (Complete.SecondBoxRegisters & Dst)
            Complete.BoxFields &= ~touchedBoxFields(Instruction.Offset, Width);
          if (BorrowWordWrite)
            Complete.BoxFields &=
                ~touchedBoxFields(16 + Instruction.Offset, Width);
        } else if (mayWriteCheckedBoxFields(State.Registers[Instruction.Dst],
                                            Instruction.Offset, Width,
                                            State.Scratch.Values)) {
          Complete.BoxFields = 0;
        }
      }
      if (mayWriteHeapRegion(
              State.Registers[Instruction.Dst], Instruction.Offset,
              Instruction.Width / kBitsPerByte, State.Scratch.Values) &&
          !BoxWrite && !InsideAllocation &&
          mayWriteCompletedAccountArray(
              State.Registers[Instruction.Dst], Instruction.Offset,
              Instruction.Width / kBitsPerByte,
              State.Scratch.Values.readValues(Complete.ArraySource),
              State.Scratch.Values.readValues(Complete.countCell()),
              State.Scratch.Values) &&
          !BeforeArray && !HeapWordBeforeArray) {
        State.CompletedPrefix.reset();
      } else {
        const bool WordStore = Instruction.Form == OperandForm::StoreReg &&
                               Width == sizeof(uint64_t);
        const auto Destination =
            WordStore && Complete.Iterator
                ? memoryAddress(State.Registers[Instruction.Dst].singleton(),
                                Instruction.Offset)
                : std::nullopt;
        const auto Update = Complete.iteratorStore(Destination, Src);
        std::optional<StoredRegisterMemory> Updated;
        for (const auto &Base :
             possibleValues(State.Registers[Instruction.Dst])) {
          auto Cells = Complete.Cells;
          if (BoxWrite) {
            Complete.invalidateCheckedBoxWrite(Cells, Width, CheckedHeapTop);
          } else if (const auto Address =
                         memoryAddress(Base, Instruction.Offset)) {
            const ProvenValueSet DestinationBase(Base);
            const bool WritesNewAllocation =
                Complete.writeInsideCurrentAllocation(
                    DestinationBase, Instruction.Offset, Width);
            const bool WritesLaterAllocation = Complete.writeInsideAllocation(
                DestinationBase, Instruction.Offset, Width);
            const bool WritesBelowSaved =
                Complete.HeapBelowArray &&
                Complete.BoundedBelowSavedCapture != 0 &&
                (Complete.BoundedBelowSavedRegisters & Dst) &&
                Instruction.Offset >= 0 &&
                uint64_t(Instruction.Offset) <= kBoundedAllocationBytes &&
                Width <= kBoundedAllocationBytes - uint64_t(Instruction.Offset);
            const auto DisjointFromOlderRecord =
                [&](const StoredRegisterMemory &Facts,
                    const RegisterValue &Cell, unsigned CellWidth) {
                  if (CellWidth != sizeof(uint64_t) ||
                      !isInitializedRecordMarker(
                          Facts.readValues(Cell).singleton()))
                    return false;
                  return (WritesNewAllocation &&
                          Complete.savedCellAboveCurrentAllocation(
                              Cell, CellWidth)) ||
                         (WritesBelowSaved &&
                          Complete.writeBelowSavedAllocationCell(
                              Complete.BoundedBelowSavedCapture, Cell,
                              CellWidth)) ||
                         (WritesLaterAllocation &&
                          Complete.writeInLaterAllocation(
                              DestinationBase, Instruction.Offset, Width, Cell,
                              CellWidth));
                };
            Cells.invalidate(*Address, Width, DisjointFromOlderRecord);
            if (StoresArray)
              Cells.writeValues(
                  *Address, RegisterValue{RegisterValue::Kind::Constant, 3, 0},
                  sizeof(uint64_t), DisjointFromOlderRecord);
            if (StoresCount)
              Cells.writeValues(
                  *Address, RegisterValue{RegisterValue::Kind::Constant, 4, 0},
                  sizeof(uint64_t), DisjointFromOlderRecord);
            if (StoresSecondBoxBorrow)
              Cells.writeValues(
                  *Address, RegisterValue{RegisterValue::Kind::Constant, 7, 0},
                  sizeof(uint64_t), DisjointFromOlderRecord);
            if (StoresFirstBox)
              Cells.writeValues(
                  *Address, RegisterValue{RegisterValue::Kind::Constant, 9, 0},
                  sizeof(uint64_t), DisjointFromOlderRecord);
            if (StoresSecondBox)
              Cells.writeValues(
                  *Address, RegisterValue{RegisterValue::Kind::Constant, 10, 0},
                  sizeof(uint64_t), DisjointFromOlderRecord);
            if (StoresInitializedRecord)
              Cells.writeValues(*Address,
                                RegisterValue{RegisterValue::Kind::Constant, 11,
                                              WritesLaterAllocation ? 1 : 0},
                                sizeof(uint64_t), DisjointFromOlderRecord);
            if (StoresRecordHeadPointer)
              Cells.writeValues(*Address, HeadPointer, sizeof(uint64_t),
                                DisjointFromOlderRecord);
            else if (StoredRecordField &&
                     Address->ValueKind == RegisterValue::Kind::StackAddress)
              Cells.writeValues(*Address, *StoredRecordField, sizeof(uint64_t),
                                DisjointFromOlderRecord);
            else if (StoresBoundedAllocation)
              Cells.writeValues(
                  *Address,
                  RegisterValue{RegisterValue::Kind::Constant, 8,
                                BoundedBelowSaved
                                    ? static_cast<int64_t>(*BoundedBelowSaved)
                                    : 0},
                  sizeof(uint64_t), DisjointFromOlderRecord);
            if (Update)
              Cells.writeValues(*Address, *Update, sizeof(uint64_t),
                                DisjointFromOlderRecord);
          } else {
            // A widened pointer cannot name a cell, but its bounded memory
            // footprint can still leave disjoint stack markers intact.
            const bool WritesBelowSaved =
                Complete.HeapBelowArray &&
                Complete.BoundedBelowSavedCapture != 0 &&
                (Complete.BoundedBelowSavedRegisters & Dst) &&
                Instruction.Offset >= 0 &&
                uint64_t(Instruction.Offset) <= kBoundedAllocationBytes &&
                Width <= kBoundedAllocationBytes - uint64_t(Instruction.Offset);
            const auto DisjointFromOlderRecord =
                [&](const StoredRegisterMemory &Facts,
                    const RegisterValue &Cell, unsigned CellWidth) {
                  const bool Proven =
                      WritesBelowSaved && CellWidth == sizeof(uint64_t) &&
                      isInitializedRecordMarker(
                          Facts.readValues(Cell).singleton()) &&
                      Complete.writeBelowSavedAllocationCell(
                          Complete.BoundedBelowSavedCapture, Cell, CellWidth);
                  return Proven;
                };
            Cells.invalidate(offsetMemoryAccess(Base, Instruction.Offset),
                             Width, DisjointFromOlderRecord);
          }
          if (!Updated)
            Updated = std::move(Cells);
          else
            Updated->meet(Cells);
        }
        Complete.Cells = std::move(*Updated);
        Complete.pruneIterator();
        Complete.finishIteratorStore(Update);
        if (Complete.Cells.readValues(Complete.ArraySource).singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 1, 0} ||
            Complete.Cells.readValues(Complete.countCell()).singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 2, 0}) {
          State.CompletedPrefix.reset();
        }
      }
    } else if (Instruction.Semantics.WritesDestination) {
      const bool Copies = Instruction.Op == Operation::Mov &&
                          Instruction.Form == OperandForm::DstSrc &&
                          Instruction.Width == kDoubleWordBitWidth;
      const bool Loads =
          Instruction.Op == Operation::Load &&
          Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth;
      const bool Array = Copies && (Complete.ArrayRegisters & Src);
      const bool Count = Copies && (Complete.CountRegisters & Src);
      const bool NextRecord = Copies && (Complete.NextRecordRegisters & Src);
      const bool InitializedRecord =
          Copies && (Complete.isNonemptyArrayBase(
                         State.Registers[Instruction.Src].singleton()) ||
                     (Complete.NonemptyOriginalCount &&
                      (Complete.ArrayRegisters & Src)) ||
                     (Complete.NextRecordRegisters & Src) ||
                     (Complete.InitializedRecordRegisters & Src) ||
                     (Complete.Iterator &&
                      (Complete.Iterator->CurrentRecordRegisters & Src)));
      const bool FirstBox = Copies && (Complete.FirstBoxRegisters & Src);
      const bool FirstBoxTail =
          (Copies && (Complete.FirstBoxTailRegisters & Src)) ||
          (Instruction.Op == Operation::Add &&
           Instruction.Form == OperandForm::DstImm &&
           Instruction.Width == kDoubleWordBitWidth &&
           normalizeImmediate(Instruction.Immediate,
                              Instruction.Semantics.Immediate) == 16 &&
           (Complete.FirstBoxRegisters & Dst));
      const bool SecondBox = Copies && (Complete.SecondBoxRegisters & Src);
      const bool SecondBoxBorrow =
          (Copies && (Complete.SecondBoxBorrowRegisters & Src)) ||
          (Instruction.Op == Operation::Add &&
           Instruction.Form == OperandForm::DstImm &&
           Instruction.Width == kDoubleWordBitWidth &&
           normalizeImmediate(Instruction.Immediate,
                              Instruction.Semantics.Immediate) == 16 &&
           (Complete.SecondBoxRegisters & Dst));
      const bool BoundedAllocation =
          Copies && (Complete.BoundedAllocationRegisters & Src);
      const bool BoundedBelowSaved =
          Copies && (Complete.BoundedBelowSavedRegisters & Src);
      const uint64_t BelowSavedCapture = Complete.BoundedBelowSavedCapture;
      const auto Address =
          Loads ? memoryAddress(State.Registers[Instruction.Src].singleton(),
                                Instruction.Offset)
                : std::nullopt;
      const auto Loaded =
          Address ? Complete.Cells.readValues(*Address).singleton()
          : (CompletedLoadMarker.ValueKind == RegisterValue::Kind::Constant &&
             (CompletedLoadMarker.Value == 9 ||
              CompletedLoadMarker.Value == 10 ||
              CompletedLoadMarker.Value == 11))
              ? CompletedLoadMarker
              : RegisterValue{};
      if (Loaded == RegisterValue{RegisterValue::Kind::Constant, 4, 0})
        Complete.trackIteratorCount(*Address);
      bool InitialCursor = false, InitialRemaining = false;
      if (auto &Iterator = Complete.Iterator) {
        const bool LoadsCursor = Address && Address == Complete.iteratorCell();
        const bool LoadsRemaining =
            Address && Address == Complete.iteratorCell(8);
        InitialCursor =
            LoadsCursor && Iterator->AtStart && !Iterator->CursorStored;
        InitialRemaining =
            LoadsRemaining && Iterator->AtStart && !Iterator->RemainingStored;
        Iterator->transferRegister(Instruction, LoadsCursor, LoadsRemaining);
      }
      Complete.ArrayRegisters &= ~Dst;
      Complete.CountRegisters &= ~Dst;
      Complete.NextRecordRegisters &= ~Dst;
      Complete.InitializedRecordRegisters &= ~Dst;
      Complete.FirstBoxRegisters &= ~Dst;
      Complete.FirstBoxTailRegisters &= ~Dst;
      Complete.SecondBoxRegisters &= ~Dst;
      Complete.SecondBoxBorrowRegisters &= ~Dst;
      Complete.BoundedAllocationRegisters &= ~Dst;
      Complete.BoundedBelowSavedRegisters &= ~Dst;
      if (!Complete.BoundedBelowSavedRegisters)
        Complete.BoundedBelowSavedCapture = 0;
      if (Array || InitialCursor ||
          Loaded == RegisterValue{RegisterValue::Kind::Constant, 1, 0} ||
          Loaded == RegisterValue{RegisterValue::Kind::Constant, 3, 0})
        Complete.ArrayRegisters |= Dst;
      if (Count || InitialRemaining ||
          Loaded == RegisterValue{RegisterValue::Kind::Constant, 2, 0} ||
          Loaded == RegisterValue{RegisterValue::Kind::Constant, 4, 0})
        Complete.CountRegisters |= Dst;
      if (NextRecord)
        Complete.NextRecordRegisters |= Dst;
      if (InitializedRecord || isInitializedRecordMarker(Loaded))
        Complete.InitializedRecordRegisters |= Dst;
      if (FirstBox || LoadsCompletedFirstBox ||
          Loaded == RegisterValue{RegisterValue::Kind::Constant, 9, 0})
        Complete.FirstBoxRegisters |= Dst;
      if (FirstBoxTail)
        Complete.FirstBoxTailRegisters |= Dst;
      if (SecondBox || LoadsCompletedSecondBox ||
          Loaded == RegisterValue{RegisterValue::Kind::Constant, 10, 0})
        Complete.SecondBoxRegisters |= Dst;
      if (SecondBoxBorrow ||
          Loaded == RegisterValue{RegisterValue::Kind::Constant, 7, 0})
        Complete.SecondBoxBorrowRegisters |= Dst;
      if (BoundedAllocation || RecordPointerWitnesses ||
          (Loaded.ValueKind == RegisterValue::Kind::Constant &&
           Loaded.Value == 8))
        Complete.BoundedAllocationRegisters |= Dst;
      if (BoundedBelowSaved ||
          (Loaded.ValueKind == RegisterValue::Kind::Constant &&
           Loaded.Value == 8 && Loaded.Offset > 0)) {
        const uint64_t Capture = BoundedBelowSaved
                                     ? BelowSavedCapture
                                     : static_cast<uint64_t>(Loaded.Offset);
        if (Complete.BoundedBelowSavedCapture != Capture) {
          Complete.BoundedBelowSavedRegisters = 0;
          Complete.BoundedBelowSavedCapture = Capture;
        }
        Complete.BoundedBelowSavedRegisters |= Dst;
      }
    }
  }
  if (State.CheckedIndex && State.CheckedIndex->ArrayBase) {
    const auto &Index = *State.CheckedIndex;
    constexpr uint64_t HeapTop = CheckedHeapTop;
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      const uint16_t Bit = registerBit(R);
      uint64_t Capacity = 0;
      if (Index.FreshFirstRegisters & Bit || Index.FirstBox & Bit)
        Capacity = 32;
      if (Index.FreshSecondRegisters & Bit || Index.SecondBox & Bit)
        Capacity = Capacity ? std::min<uint64_t>(Capacity, 40) : 40;
      if (Index.CurrentRecord & Bit)
        Capacity = Capacity ? std::min<uint64_t>(Capacity, 48) : 48;
      if (Index.ArrayBaseRegisters & Bit)
        Capacity = Capacity ? std::min<uint64_t>(Capacity, 48) : 48;
      if (!Capacity)
        continue;
      // The role carries exact object identity. Reconstruct only its common
      // numeric heap envelope when an acyclic join dropped loop-local
      // captures, so ordinary memory effects still separate heap and stack.
      const RegisterValue Bounds = unsignedRangeValue(
          {kHeapStart + sizeof(uint64_t), HeapTop - Capacity});
      if (State.Registers[R].unknown())
        State.Registers[R] = Bounds;
      if (State.Origins[R].unknown())
        State.Origins[R] = Bounds;
    }
  }
  bool CertifiedHeapObjectWrite = false;
  const uint16_t CountCarriersBefore = State.ValidatedAccountCountCarriers;
  if (State.CheckedIndex && State.CheckedIndex->ArrayBase &&
      Instruction.Op == Operation::Store &&
      mayWriteHeapRegion(State.Registers[Instruction.Dst], Instruction.Offset,
                         Instruction.Width / kBitsPerByte,
                         State.Scratch.Values)) {
    auto &Index = *State.CheckedIndex;
    const uint64_t Width = Instruction.Width / kBitsPerByte;
    const bool First =
        (Index.FreshFirstRegisters & registerBit(Instruction.Dst)) &&
        Instruction.Offset >= 0 && Instruction.Offset <= 32 &&
        Width <= 32 - uint64_t(Instruction.Offset);
    const bool Second =
        (Index.FreshSecondRegisters & registerBit(Instruction.Dst)) &&
        Instruction.Offset >= 0 && Instruction.Offset <= 40 &&
        Width <= 40 - uint64_t(Instruction.Offset);
    const bool BorrowFirst = (Index.FirstBox & registerBit(Instruction.Dst)) &&
                             Instruction.Offset >= 0 &&
                             Instruction.Offset <= 32 &&
                             Width <= 32 - uint64_t(Instruction.Offset);
    const bool BorrowSecond =
        (Index.SecondBox & registerBit(Instruction.Dst)) &&
        Instruction.Offset >= 0 && Instruction.Offset <= 40 &&
        Width <= 40 - uint64_t(Instruction.Offset);
    const bool CurrentRecord =
        (Index.CurrentRecord & registerBit(Instruction.Dst)) &&
        Instruction.Offset >= 0 && Instruction.Offset <= 48 &&
        Width <= 48 - uint64_t(Instruction.Offset);
    CertifiedHeapObjectWrite =
        First || Second || BorrowFirst || BorrowSecond || CurrentRecord;
    if (!First && !Second && !BorrowFirst && !BorrowSecond && !CurrentRecord) {
      Index.clearPrefix();
    } else {
      if (BorrowSecond || Second) {
        const uint8_t Touched = touchedBoxFields(Instruction.Offset, Width);
        // A pre-existing box may be shared by any duplicate record.
        if (BorrowSecond)
          Index.PrefixBoxFields &= ~Touched;
        Index.PendingBoxFields &= ~Touched;
        if (Second) {
          Index.FreshBoxFields &= ~Touched;
          if (Instruction.Form == OperandForm::StoreReg &&
              Width == sizeof(uint64_t)) {
            const uint16_t Source = registerBit(Instruction.Src);
            const auto Value = State.Registers[Instruction.Src].singleton();
            if (Instruction.Offset == 16 &&
                Value == RegisterValue{RegisterValue::Kind::Constant, 0, 0})
              Index.FreshBoxFields |= BorrowZero;
            if (Instruction.Offset == 24 && (Index.DataAddress & Source))
              Index.FreshBoxFields |= DataInInput;
            if (Instruction.Offset == 32 && (Index.DataLength & Source))
              Index.FreshBoxFields |= LengthBounded;
          }
        }
      }
      if ((BorrowFirst || BorrowSecond) &&
          Instruction.Offset < int64_t(sizeof(uint64_t))) {
        const uint16_t Source = registerBit(Instruction.Src);
        const bool UpdatesFirst = BorrowFirst &&
                                  Instruction.Form == OperandForm::StoreReg &&
                                  Instruction.Offset == 0 &&
                                  Instruction.Width == kDoubleWordBitWidth &&
                                  (Index.FirstNextCount & Source);
        const bool UpdatesSecond = BorrowSecond &&
                                   Instruction.Form == OperandForm::StoreReg &&
                                   Instruction.Offset == 0 &&
                                   Instruction.Width == kDoubleWordBitWidth &&
                                   (Index.SecondNextCount & Source);
        if ((!BorrowFirst || UpdatesFirst) &&
            (!BorrowSecond || UpdatesSecond)) {
          Index.BorrowFirstUpdated |= UpdatesFirst;
          Index.BorrowSecondUpdated |= UpdatesSecond;
        } else {
          Index.clearPrefix();
        }
      }
      if ((First || Second) && Instruction.Offset < int64_t(sizeof(uint64_t)) &&
          Index.ArrayBase) {
        const bool One = Instruction.Form == OperandForm::StoreReg &&
                         Instruction.Offset == 0 &&
                         Instruction.Width == kDoubleWordBitWidth &&
                         State.Registers[Instruction.Src].singleton() ==
                             RegisterValue{RegisterValue::Kind::Constant, 1, 0};
        if (First)
          Index.FreshFirstCount = One;
        if (Second)
          Index.FreshSecondCount = One;
      }
      if (CurrentRecord && Index.ArrayBase) {
        const uint64_t Offset = uint64_t(Instruction.Offset);
        const auto Overlaps = [&](uint64_t Field) {
          return Offset < Field + sizeof(uint64_t) && Field < Offset + Width;
        };
        const uint16_t Source = registerBit(Instruction.Src);
        for (unsigned Field = 0; Field < 3; ++Field) {
          const uint64_t Position = 40 + Field;
          if (Instruction.Offset < 0 || Offset >= Position + 1 ||
              Position >= Offset + Width)
            continue;
          const uint8_t Bit = uint8_t{1} << Field;
          const bool BooleanStore =
              Instruction.Form == OperandForm::StoreReg && Offset == Position &&
              Width == 1 && !State.Registers[Instruction.Src].unknown() &&
              llvm::all_of(State.Registers[Instruction.Src].values(),
                           [&](const RegisterValue &Value) {
                             const auto Bounds =
                                 State.Scratch.Values.valueRange(Value);
                             return Bounds && Bounds->Upper <= 1;
                           });
          if (BooleanStore)
            Index.PendingBooleanFields |= Bit;
          else
            Index.PendingBooleanFields &= ~Bit;
        }
        if (Overlaps(0))
          Index.PendingKeyPointer = Instruction.Form == OperandForm::StoreReg &&
                                    Offset == 0 && Width == sizeof(uint64_t) &&
                                    (Index.KeyPointer & Source);
        const bool OriginalFirst = Index.HeapCursorStage == 72 &&
                                   Index.FreshFirstCount &&
                                   (Index.FreshFirstRegisters & Source);
        const bool OriginalSecond = Index.HeapCursorStage == 72 &&
                                    Index.FreshSecondCount &&
                                    (Index.FreshSecondRegisters & Source);
        const bool DuplicateFirst =
            Index.HeapCursorStage == 0 && Index.PairedEarlier &&
            Index.BorrowFirstUpdated && Index.BorrowSecondUpdated &&
            (Index.FirstBox & Source);
        const bool DuplicateSecond =
            Index.HeapCursorStage == 0 && Index.PairedEarlier &&
            Index.BorrowFirstUpdated && Index.BorrowSecondUpdated &&
            (Index.SecondBox & Source);
        if (Overlaps(8))
          Index.PendingFirst = Instruction.Form == OperandForm::StoreReg &&
                               Offset == 8 && Width == sizeof(uint64_t) &&
                               (OriginalFirst || DuplicateFirst);
        if (Overlaps(16)) {
          Index.PendingSecond = Instruction.Form == OperandForm::StoreReg &&
                                Offset == 16 && Width == sizeof(uint64_t) &&
                                (OriginalSecond || DuplicateSecond);
          Index.PendingBoxFields = !Index.PendingSecond ? 0
                                   : OriginalSecond     ? Index.FreshBoxFields
                                                        : Index.PrefixBoxFields;
        }
        if (Overlaps(24))
          Index.PendingInputPointer =
              Instruction.Form == OperandForm::StoreReg && Offset == 24 &&
              Width == sizeof(uint64_t) && (Index.InputPointer & Source);
      }
    }
  }
  // A validated current header starts at least eight bytes after the count
  // word. Its original-length field occupies +4..+7; the serializer's next
  // header and data_len fields cannot overlap that four-byte store.
  const bool StoresCurrentOriginalLength =
      State.ValidatedInputLayoutIntact && State.CheckedIndex &&
      Instruction.Op == Operation::Store &&
      Instruction.Width == kWordBitWidth && Instruction.Offset == 4 &&
      (State.CheckedIndex->HeaderAddress & registerBit(Instruction.Dst));
  const uint16_t CurrentIndexBefore =
      State.CheckedIndex ? State.CheckedIndex->Current : 0;
  const uint16_t NextIndexBefore =
      State.CheckedIndex ? State.CheckedIndex->Next : 0;
  const uint16_t EarlierIndexBefore =
      State.CheckedIndex ? State.CheckedIndex->Earlier : 0;
  const uint16_t ScaledCurrentBefore =
      State.CheckedIndex ? State.CheckedIndex->ScaledCurrent : 0;
  const uint16_t ScaledEarlierBefore =
      State.CheckedIndex ? State.CheckedIndex->ScaledEarlier : 0;
  const uint16_t CurrentRecordBefore =
      State.CheckedIndex ? State.CheckedIndex->CurrentRecord : 0;
  const uint16_t EarlierRecordBefore =
      State.CheckedIndex ? State.CheckedIndex->EarlierRecord : 0;
  const auto EarlierRecordSourcesBefore =
      State.CheckedIndex ? State.CheckedIndex->EarlierRecordSources
                         : std::array<uint16_t, kRegisterCount>{};
  const uint16_t FirstBoxBefore =
      State.CheckedIndex ? State.CheckedIndex->FirstBox : 0;
  const uint16_t SecondBoxBefore =
      State.CheckedIndex ? State.CheckedIndex->SecondBox : 0;
  const uint16_t FirstCountBefore =
      State.CheckedIndex ? State.CheckedIndex->FirstCount : 0;
  const uint16_t SecondCountBefore =
      State.CheckedIndex ? State.CheckedIndex->SecondCount : 0;
  const uint16_t FirstNextCountBefore =
      State.CheckedIndex ? State.CheckedIndex->FirstNextCount : 0;
  const uint16_t SecondNextCountBefore =
      State.CheckedIndex ? State.CheckedIndex->SecondNextCount : 0;
  const uint16_t FreshFirstBefore =
      State.CheckedIndex ? State.CheckedIndex->FreshFirstRegisters : 0;
  const uint16_t FreshSecondBefore =
      State.CheckedIndex ? State.CheckedIndex->FreshSecondRegisters : 0;
  const uint16_t ArrayBaseBefore =
      State.CheckedIndex ? State.CheckedIndex->ArrayBaseRegisters : 0;
  const bool PrefixAtCurrentIndex = State.CheckedIndex &&
                                    State.CheckedIndex->InitializedPrefix &&
                                    !State.CheckedIndex->RecordCommittedForNext;
  const bool LoadsEarlierFirst =
      PrefixAtCurrentIndex && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      Instruction.Offset == 8 &&
      (EarlierRecordBefore & registerBit(Instruction.Src)) &&
      State.CheckedIndex->EarlierRecordSources[Instruction.Src];
  const bool LoadsEarlierSecond =
      PrefixAtCurrentIndex && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      Instruction.Offset == 16 &&
      (EarlierRecordBefore & registerBit(Instruction.Src)) &&
      (State.CheckedIndex->FirstEarlierScale &
       State.CheckedIndex->EarlierRecordSources[Instruction.Src]) &&
      FirstBoxBefore;
  const bool LoadsEarlierInputPointer =
      PrefixAtCurrentIndex && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      Instruction.Offset == 24 &&
      (EarlierRecordBefore & registerBit(Instruction.Src));
  const bool LoadsEarlierKeyPointer =
      PrefixAtCurrentIndex && State.CheckedIndex->KeyPointerPrefix &&
      Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      Instruction.Offset == 0 &&
      (EarlierRecordBefore & registerBit(Instruction.Src));
  const uint8_t RecordBooleanField =
      Instruction.Offset >= 40 && Instruction.Offset <= 42
          ? uint8_t{1} << (Instruction.Offset - 40)
          : 0;
  const bool LoadsEarlierBoolean =
      PrefixAtCurrentIndex && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kBitsPerByte &&
      (EarlierRecordBefore & registerBit(Instruction.Src)) &&
      (State.CheckedIndex->PrefixBooleanFields & RecordBooleanField);
  const bool LoadsFirstCount =
      PrefixAtCurrentIndex && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      Instruction.Offset == 0 &&
      (FirstBoxBefore & registerBit(Instruction.Src));
  const bool LoadsSecondCount =
      PrefixAtCurrentIndex && Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      Instruction.Offset == 0 &&
      (SecondBoxBefore & registerBit(Instruction.Src));
  const uint16_t HeaderOffsetBefore =
      State.CheckedIndex ? State.CheckedIndex->HeaderOffset : 0;
  const uint16_t HeaderAddressBefore =
      State.CheckedIndex ? State.CheckedIndex->HeaderAddress : 0;
  const uint16_t MarkerBefore =
      State.CheckedIndex ? State.CheckedIndex->Marker : 0;
  const uint16_t DataLengthBefore =
      State.CheckedIndex ? State.CheckedIndex->DataLength : 0;
  const uint16_t OffsetPlusLengthBefore =
      State.CheckedIndex ? State.CheckedIndex->OffsetPlusLength : 0;
  const uint16_t OffsetBeforeAlignBefore =
      State.CheckedIndex ? State.CheckedIndex->OffsetBeforeAlign : 0;
  const uint16_t OffsetAlignedBefore =
      State.CheckedIndex ? State.CheckedIndex->OffsetAligned : 0;
  const uint16_t BeforeNextEightBefore =
      State.CheckedIndex ? State.CheckedIndex->BeforeNextEight : 0;
  const uint16_t NextHeaderOffsetBefore =
      State.CheckedIndex ? State.CheckedIndex->NextHeaderOffset : 0;
  const bool TerminalBefore =
      State.CheckedIndex && State.CheckedIndex->Terminal;
  const uint16_t TailOffsetBefore =
      TerminalBefore ? State.CheckedIndex->TailOffset : 0;
  const uint16_t TailAddressBefore =
      TerminalBefore ? State.CheckedIndex->TailAddress : 0;
  const uint16_t TailLengthBefore =
      TerminalBefore ? State.CheckedIndex->TailLength : 0;
  const uint16_t InstructionDataOffsetBefore =
      TerminalBefore ? State.CheckedIndex->InstructionDataOffset : 0;
  const uint16_t ProgramIDOffsetBefore =
      TerminalBefore ? State.CheckedIndex->ProgramIDOffset : 0;
  const bool InputBaseDstBefore =
      State.Registers[Instruction.Dst].singleton() ==
      RegisterValue{RegisterValue::Kind::Constant, kInputStart, 0};
  const bool InputBaseSrcBefore =
      State.Registers[Instruction.Src].singleton() ==
      RegisterValue{RegisterValue::Kind::Constant, kInputStart, 0};
  const bool LoadsTailLength =
      TerminalBefore && State.ValidatedInputLayoutIntact &&
      Instruction.Op == Operation::Load && Instruction.Offset == 0 &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      (TailAddressBefore & registerBit(Instruction.Src));
  const bool LoadsEmptyTailLength =
      State.ValidatedInputEmpty && State.ValidatedInputLayoutIntact &&
      Instruction.Op == Operation::Load && Instruction.Offset == 0 &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      effectiveAddress(State.Registers[Instruction.Src].singleton(), 0) ==
          kInputStart + firstAccountOffset();
  const bool OriginalBefore =
      State.CheckedIndex && State.CheckedIndex->Original;
  const bool LoadsValidatedMarker =
      State.ValidatedInputLayoutIntact && State.CheckedIndex &&
      Instruction.Op == Operation::Load && Instruction.Offset == 0 &&
      Instruction.Semantics.MemoryWidth == kBitsPerByte &&
      (HeaderAddressBefore & registerBit(Instruction.Src));
  const bool LoadsValidatedDataLength =
      State.ValidatedInputLayoutIntact && OriginalBefore &&
      Instruction.Op == Operation::Load &&
      Instruction.Offset ==
          getAccountFieldInfo(AccountABI::V1, AccountField::DataLen)->Offset &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      (HeaderAddressBefore & registerBit(Instruction.Src));
  const bool LoadsValidatedBoolean =
      State.ValidatedInputLayoutIntact && OriginalBefore &&
      Program.RuntimeAccountABI == AccountABI::V1 &&
      Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kBitsPerByte &&
      (HeaderAddressBefore & registerBit(Instruction.Src)) &&
      (Instruction.Offset ==
           getAccountFieldInfo(AccountABI::V1, AccountField::IsSigner)
               ->Offset ||
       Instruction.Offset ==
           getAccountFieldInfo(AccountABI::V1, AccountField::IsWritable)
               ->Offset ||
       Instruction.Offset ==
           getAccountFieldInfo(AccountABI::V1, AccountField::Executable)
               ->Offset);
  const auto LoadsIndexSpill = [&](const StoredRegisterMemory &Spills) {
    return Instruction.Op == Operation::Load &&
           Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
           !Spills.empty() &&
           llvm::all_of(
               possibleValues(State.Registers[Instruction.Src]),
               [&](const auto &Base) {
                 const auto Address = memoryAddress(Base, Instruction.Offset);
                 return Address &&
                        Spills.readValues(*Address).singleton() ==
                            RegisterValue{RegisterValue::Kind::Constant, 1, 0};
               });
  };
  const bool LoadsCurrentIndex =
      State.CheckedIndex && LoadsIndexSpill(State.CheckedIndex->CurrentSpills);
  const bool LoadsNextIndex =
      State.CheckedIndex && LoadsIndexSpill(State.CheckedIndex->NextSpills);
  const bool LoadsEarlierIndex =
      State.CheckedIndex && LoadsIndexSpill(State.CheckedIndex->EarlierSpills);
  const bool LoadsFreshFirstSpill =
      State.CheckedIndex &&
      LoadsIndexSpill(State.CheckedIndex->FreshFirstSpills);
  const bool LoadsArrayBaseSpill =
      State.CheckedIndex &&
      LoadsIndexSpill(State.CheckedIndex->ArrayBaseSpills);
  const bool LoadsInputPointerSpill =
      State.CheckedIndex &&
      LoadsIndexSpill(State.CheckedIndex->InputPointerSpills);
  const uint16_t InputPointerBefore =
      State.CheckedIndex ? State.CheckedIndex->InputPointer : 0;
  const uint16_t KeyPointerBefore =
      State.CheckedIndex ? State.CheckedIndex->KeyPointer : 0;
  const auto CountLoadAddress =
      Instruction.Op == Operation::Load && State.ValidatedInputCountWordIntact
          ? effectiveAddress(State.Registers[Instruction.Src].singleton(),
                             Instruction.Offset)
          : std::nullopt;
  const bool LoadsCountSpill =
      Instruction.Op == Operation::Load &&
      State.ValidatedInputCountWordIntact &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      !State.ValidatedAccountCountSpills.empty() &&
      llvm::all_of(
          possibleValues(State.Registers[Instruction.Src]),
          [&](const auto &Base) {
            const auto Address = memoryAddress(Base, Instruction.Offset);
            return Address &&
                   State.ValidatedAccountCountSpills.readValues(*Address)
                           .singleton() ==
                       RegisterValue{RegisterValue::Kind::Constant, 1, 0};
          });
  const auto LoadAddress =
      Instruction.Op == Operation::Load && State.ValidatedInputBytesIntact
          ? effectiveAddress(State.Registers[Instruction.Src].singleton(),
                             Instruction.Offset)
          : std::nullopt;
  if (State.ValidatedInputBytesIntact) {
    if (Instruction.Op == Operation::Store) {
      if (!CertifiedHeapObjectWrite &&
          mayWriteInputRegion(
              State.Registers[Instruction.Dst], Instruction.Offset,
              Instruction.Width / kBitsPerByte, State.Scratch.Values))
        State.ValidatedInputBytesIntact = false;
    } else if (Instruction.Call == CallKind::Syscall) {
      if (!Instruction.Syscall ||
          hasEffect(Instruction.Syscall->Effects, SyscallEffect::CPI)) {
        State.ValidatedInputBytesIntact = false;
      } else {
        for (const auto &Window : getSyscallMemory(Instruction.Syscall->ID)) {
          if (Window.Access != SyscallMemoryAccess::Write)
            continue;
          std::optional<uint64_t> Bytes = Window.fixedBytes();
          if (!Bytes)
            if (const auto Length = Window.lengthArgument()) {
              const auto Value =
                  State.Registers[argumentRegister(*Length)].singleton();
              if (Value.ValueKind == RegisterValue::Kind::Constant)
                Bytes = Value.Value;
            }
          if (!Bytes || mayWriteInputRegion(
                            State.Registers[argumentRegister(Window.Argument)],
                            0, *Bytes, State.Scratch.Values)) {
            State.ValidatedInputBytesIntact = false;
            break;
          }
        }
      }
    } else if (Instruction.Call != CallKind::None) {
      // The interprocedural call owner restores this fact only after applying
      // a complete callee effect footprint to its actual input registers.
      State.ValidatedInputBytesIntact = false;
    }
  }
  if (State.ValidatedInputLayoutIntact) {
    if (Instruction.Op == Operation::Store) {
      if (!CertifiedHeapObjectWrite && !StoresCurrentOriginalLength &&
          mayWriteInputRegion(
              State.Registers[Instruction.Dst], Instruction.Offset,
              Instruction.Width / kBitsPerByte, State.Scratch.Values))
        State.ValidatedInputLayoutIntact = false;
    } else if (Instruction.Call == CallKind::Syscall) {
      if (!Instruction.Syscall ||
          hasEffect(Instruction.Syscall->Effects, SyscallEffect::CPI)) {
        State.ValidatedInputLayoutIntact = false;
      } else {
        for (const auto &Window : getSyscallMemory(Instruction.Syscall->ID)) {
          if (Window.Access != SyscallMemoryAccess::Write)
            continue;
          std::optional<uint64_t> Bytes = Window.fixedBytes();
          if (!Bytes)
            if (const auto Length = Window.lengthArgument()) {
              const auto Value =
                  State.Registers[argumentRegister(*Length)].singleton();
              if (Value.ValueKind == RegisterValue::Kind::Constant)
                Bytes = Value.Value;
            }
          if (!Bytes || mayWriteInputRegion(
                            State.Registers[argumentRegister(Window.Argument)],
                            0, *Bytes, State.Scratch.Values)) {
            State.ValidatedInputLayoutIntact = false;
            break;
          }
        }
      }
    } else if (Instruction.Call != CallKind::None) {
      State.ValidatedInputLayoutIntact = false;
    }
  }
  if (State.ValidatedInputCountWordIntact) {
    if (Instruction.Op == Operation::Store) {
      if (!CertifiedHeapObjectWrite && !StoresCurrentOriginalLength &&
          mayWriteInputCountWord(
              State.Registers[Instruction.Dst], Instruction.Offset,
              Instruction.Width / kBitsPerByte, State.Scratch.Values))
        State.ValidatedInputCountWordIntact = false;
    } else if (Instruction.Call == CallKind::Syscall) {
      if (!Instruction.Syscall ||
          hasEffect(Instruction.Syscall->Effects, SyscallEffect::CPI)) {
        State.ValidatedInputCountWordIntact = false;
      } else {
        for (const auto &Window : getSyscallMemory(Instruction.Syscall->ID)) {
          if (Window.Access != SyscallMemoryAccess::Write)
            continue;
          std::optional<uint64_t> Bytes = Window.fixedBytes();
          if (!Bytes)
            if (const auto Length = Window.lengthArgument()) {
              const auto Value =
                  State.Registers[argumentRegister(*Length)].singleton();
              if (Value.ValueKind == RegisterValue::Kind::Constant)
                Bytes = Value.Value;
            }
          if (!Bytes || mayWriteInputCountWord(
                            State.Registers[argumentRegister(Window.Argument)],
                            0, *Bytes, State.Scratch.Values)) {
            State.ValidatedInputCountWordIntact = false;
            break;
          }
        }
      }
    } else if (Instruction.Call != CallKind::None) {
      State.ValidatedInputCountWordIntact = false;
    }
  }
  if (!State.ValidatedInputCountWordIntact) {
    State.ValidatedAccountCountCarriers = 0;
    State.ValidatedInputHasAccount = false;
    State.ValidatedInputEmpty = false;
    State.ValidatedAccountCountSpills.clear();
    State.CheckedIndex.reset();
  } else if (State.CheckedIndex && !State.ValidatedInputLayoutIntact) {
    State.CheckedIndex->clearCursor();
    State.CheckedIndex->clearPrefix();
  } else if (!State.ValidatedInputLayoutIntact) {
    State.ValidatedInputEmpty = false;
  } else if (Instruction.Call != CallKind::None) {
    State.ValidatedAccountCountCarriers &=
        ~((uint16_t{1} << callClobberedRegisterCount(Instruction.Call)) - 1);
  } else if (Instruction.Semantics.WritesDestination) {
    State.ValidatedAccountCountCarriers &= ~registerBit(Instruction.Dst);
    if (Instruction.Op == Operation::Mov &&
        Instruction.Form == OperandForm::DstSrc &&
        Instruction.Width == kDoubleWordBitWidth &&
        (CountCarriersBefore & registerBit(Instruction.Src)))
      State.ValidatedAccountCountCarriers |= registerBit(Instruction.Dst);
    if (Instruction.Op == Operation::Load &&
        ((CountLoadAddress && *CountLoadAddress == kInputStart) ||
         LoadsCountSpill) &&
        Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
        Program.RuntimeAccountABI == AccountABI::V1)
      State.ValidatedAccountCountCarriers |= registerBit(Instruction.Dst);
  }
  State.ValidatedArraySizeCarriers =
      State.ValidatedInputCountWordIntact
          ? updatedArraySizeCarriers(State.ValidatedArraySizeCarriers,
                                     CountCarriersBefore, Instruction)
          : 0;
  if (Instruction.Call != CallKind::None || !State.ValidatedInputLayoutIntact ||
      !State.ValidatedInputCountWordIntact)
    State.CertifiedArrayAllocation.reset();
  if ((!State.ValidatedInputHasAccount &&
       (!State.CheckedIndex || !State.CheckedIndex->Terminal)) ||
      Instruction.Call == CallKind::Syscall) {
    State.CheckedIndex.reset();
  } else if (Instruction.Op == Operation::Mov &&
             Instruction.Form == OperandForm::DstImm &&
             Instruction.Width == kDoubleWordBitWidth &&
             Instruction.Immediate == 0 &&
             (!State.CheckedIndex || State.CheckedIndex->First)) {
    if (!State.CheckedIndex) {
      State.CheckedIndex.emplace();
      State.CheckedIndex->CurrentSpills.setCoordinates(Coordinates);
      State.CheckedIndex->NextSpills.setCoordinates(Coordinates);
      State.CheckedIndex->EarlierSpills.setCoordinates(Coordinates);
      State.CheckedIndex->ArrayBaseSpills.setCoordinates(Coordinates);
      State.CheckedIndex->FreshFirstSpills.setCoordinates(Coordinates);
      State.CheckedIndex->InputPointerSpills.setCoordinates(Coordinates);
    }
    State.CheckedIndex->Current |= registerBit(Instruction.Dst);
    State.CheckedIndex->Next &= ~registerBit(Instruction.Dst);
    State.CheckedIndex->Earlier &= ~registerBit(Instruction.Dst);
    if (State.CertifiedArrayAllocation && State.ValidatedInputLayoutIntact &&
        State.Scratch.Values.readValues(kHeapStart).singleton() ==
            *State.CertifiedArrayAllocation) {
      // i=0 has an empty initialized prefix. The matched allocator's returned
      // value equals the heap cursor at this point; later array accesses must
      // separately prove that they use this exact base.
      State.CheckedIndex->ArrayBase = *State.CertifiedArrayAllocation;
      for (unsigned R = 0; R < kRegisterCount; ++R)
        if (State.Registers[R].singleton() == *State.CertifiedArrayAllocation)
          State.CheckedIndex->ArrayBaseRegisters |= registerBit(R);
      State.Scratch.Values.visitScalarCells([&](const RegisterValue &Address,
                                                unsigned Width,
                                                const ProvenValueSet &Value) {
        if (Address.ValueKind == RegisterValue::Kind::StackAddress &&
            Width == sizeof(uint64_t) &&
            Value.singleton() == *State.CertifiedArrayAllocation)
          State.CheckedIndex->ArrayBaseSpills.writeValues(
              Address, RegisterValue{RegisterValue::Kind::Constant, 1, 0});
      });
      State.CheckedIndex->InitializedPrefix = true;
      State.CheckedIndex->KeyPointerPrefix = true;
      State.CheckedIndex->PrefixBoxFields = AllBoxFields;
      State.CheckedIndex->PrefixBooleanFields = AllRecordBooleanFields;
      State.CheckedIndex->HeapCursorEnvelope = true;
      State.CheckedIndex->HeapCursorStage = 0;
      State.CheckedIndex->RecordCommittedForNext = false;
      State.CertifiedArrayAllocation.reset();
    }
    if (State.ValidatedInputLayoutIntact &&
        Program.RuntimeAccountABI == AccountABI::V1)
      for (unsigned R = 0; R < kRegisterCount; ++R)
        if (R != Instruction.Dst &&
            State.Registers[R].singleton() ==
                RegisterValue{RegisterValue::Kind::Constant,
                              firstAccountOffset(), 0})
          State.CheckedIndex->HeaderOffset |= registerBit(R);
  } else if (State.CheckedIndex && Instruction.Call != CallKind::None) {
    const uint16_t Clobbered =
        (uint16_t{1} << callClobberedRegisterCount(Instruction.Call)) - 1;
    State.CheckedIndex->Current &= ~Clobbered;
    State.CheckedIndex->Next &= ~Clobbered;
    State.CheckedIndex->Earlier &= ~Clobbered;
  } else if (State.CheckedIndex && Instruction.Semantics.WritesDestination) {
    const uint16_t Dst = registerBit(Instruction.Dst);
    State.CheckedIndex->Current &= ~Dst;
    State.CheckedIndex->Next &= ~Dst;
    State.CheckedIndex->Earlier &= ~Dst;
    if (Instruction.Op == Operation::Mov &&
        Instruction.Form == OperandForm::DstSrc &&
        Instruction.Width == kDoubleWordBitWidth) {
      if (CurrentIndexBefore & registerBit(Instruction.Src))
        State.CheckedIndex->Current |= Dst;
      if (NextIndexBefore & registerBit(Instruction.Src))
        State.CheckedIndex->Next |= Dst;
      if (EarlierIndexBefore & registerBit(Instruction.Src))
        State.CheckedIndex->Earlier |= Dst;
    } else if (Instruction.Op == Operation::Add &&
               Instruction.Form == OperandForm::DstImm &&
               Instruction.Width == kDoubleWordBitWidth &&
               normalizeImmediate(Instruction.Immediate,
                                  Instruction.Semantics.Immediate) == 1 &&
               (CurrentIndexBefore & Dst)) {
      // i<n<=255, so the machine addition cannot wrap.
      State.CheckedIndex->Next |= Dst;
      auto &Index = *State.CheckedIndex;
      const bool CompletedOriginal = Index.HeapCursorStage == 72;
      const bool CompletedDuplicate =
          Index.HeapCursorStage == 0 && Index.PairedEarlier &&
          Index.BorrowFirstUpdated && Index.BorrowSecondUpdated;
      const bool CompletedBothBranches =
          Index.HeapCursorStage == CheckedCountIndex::ReadyStage;
      if (Index.RecordCommittedForNext) {
        // The same checked i is incremented in another carrier. The first
        // increment already committed record i; this one only names i+1.
      } else if (!Index.InitializedPrefix || !Index.HeapCursorEnvelope ||
                 !Index.PendingFirst || !Index.PendingSecond ||
                 !Index.PendingInputPointer ||
                 (!CompletedOriginal && !CompletedDuplicate &&
                  !CompletedBothBranches)) {
        Index.clearPrefix();
      } else {
        // Both paired box fields and the input pointer of record i are now
        // present. The original pair consumed 72 aligned bytes; a duplicate
        // retained the cursor.
        // Either way its lower bound weakens with the checked i+1.
        Index.HeapCursorStage = 0;
        Index.RecordCommittedForNext = true;
        Index.PrefixBoxFields &= Index.PendingBoxFields;
        Index.KeyPointerPrefix &= Index.PendingKeyPointer;
        Index.PrefixBooleanFields &= Index.PendingBooleanFields;
        Index.PendingBoxFields = Index.FreshBoxFields = 0;
        Index.PendingBooleanFields = 0;
        Index.FreshFirst.reset();
        Index.FreshSecond.reset();
        Index.FreshFirstRegisters = Index.FreshSecondRegisters = 0;
        Index.FreshFirstSpills.clear();
        Index.FreshFirstCount = Index.FreshSecondCount = false;
        Index.PendingFirst = Index.PendingSecond = false;
        Index.PendingInputPointer = false;
        Index.PendingKeyPointer = false;
        Index.ScaledCurrent = Index.ScaledEarlier = 0;
        Index.CurrentRecord = Index.EarlierRecord = 0;
        Index.EarlierRecordSources.fill(0);
        Index.FirstEarlierScale = 0;
        Index.PairedEarlier = false;
        Index.BorrowFirstUpdated = Index.BorrowSecondUpdated = false;
        Index.FirstBox = Index.SecondBox = 0;
        Index.FirstCount = Index.SecondCount = 0;
        Index.FirstNextCount = Index.SecondNextCount = 0;
      }
    } else if (Instruction.Op == Operation::Load) {
      if (LoadsCurrentIndex)
        State.CheckedIndex->Current |= Dst;
      if (LoadsNextIndex)
        State.CheckedIndex->Next |= Dst;
      if (LoadsEarlierIndex)
        State.CheckedIndex->Earlier |= Dst;
    }
  }
  if (State.CheckedIndex && State.CheckedIndex->ArrayBase &&
      Instruction.Semantics.WritesDestination) {
    auto &Index = *State.CheckedIndex;
    const uint16_t Dst = registerBit(Instruction.Dst);
    const uint16_t Src = registerBit(Instruction.Src);
    const bool Copy = Instruction.Op == Operation::Mov &&
                      Instruction.Form == OperandForm::DstSrc &&
                      Instruction.Width == kDoubleWordBitWidth;
    const bool Scales =
        Instruction.Op == Operation::Mul &&
        Instruction.Form == OperandForm::DstImm &&
        Instruction.Width == kDoubleWordBitWidth &&
        normalizeImmediate(Instruction.Immediate,
                           Instruction.Semantics.Immediate) == 48;
    const bool Adds = Instruction.Op == Operation::Add &&
                      Instruction.Form == OperandForm::DstSrc &&
                      Instruction.Width == kDoubleWordBitWidth;
    const bool BaseInDst =
        (ArrayBaseBefore & Dst) ||
        State.Registers[Instruction.Dst].singleton() == *Index.ArrayBase;
    const bool BaseInSrc =
        (ArrayBaseBefore & Src) ||
        State.Registers[Instruction.Src].singleton() == *Index.ArrayBase;
    Index.ScaledCurrent &= ~Dst;
    Index.ScaledEarlier &= ~Dst;
    Index.CurrentRecord &= ~Dst;
    Index.EarlierRecord &= ~Dst;
    Index.EarlierRecordSources[Instruction.Dst] = 0;
    for (auto &Sources : Index.EarlierRecordSources)
      Sources &= ~Dst;
    Index.FirstEarlierScale &= ~Dst;
    Index.FirstBox &= ~Dst;
    Index.SecondBox &= ~Dst;
    Index.FirstCount &= ~Dst;
    Index.SecondCount &= ~Dst;
    Index.FirstNextCount &= ~Dst;
    Index.SecondNextCount &= ~Dst;
    Index.FreshFirstRegisters &= ~Dst;
    Index.FreshSecondRegisters &= ~Dst;
    Index.ArrayBaseRegisters &= ~Dst;
    if (Copy) {
      if (ScaledCurrentBefore & Src)
        Index.ScaledCurrent |= Dst;
      if (ScaledEarlierBefore & Src)
        Index.ScaledEarlier |= Dst;
      if (CurrentRecordBefore & Src)
        Index.CurrentRecord |= Dst;
      if (EarlierRecordBefore & Src)
        Index.EarlierRecord |= Dst;
      Index.EarlierRecordSources[Instruction.Dst] =
          EarlierRecordSourcesBefore[Instruction.Src] & ~Dst;
      if (FirstBoxBefore & Src)
        Index.FirstBox |= Dst;
      if (SecondBoxBefore & Src)
        Index.SecondBox |= Dst;
      if (FirstCountBefore & Src)
        Index.FirstCount |= Dst;
      if (SecondCountBefore & Src)
        Index.SecondCount |= Dst;
      if (FirstNextCountBefore & Src)
        Index.FirstNextCount |= Dst;
      if (SecondNextCountBefore & Src)
        Index.SecondNextCount |= Dst;
      if (FreshFirstBefore & Src)
        Index.FreshFirstRegisters |= Dst;
      if (FreshSecondBefore & Src)
        Index.FreshSecondRegisters |= Dst;
      if (ArrayBaseBefore & Src)
        Index.ArrayBaseRegisters |= Dst;
    } else if (Scales) {
      if (CurrentIndexBefore & Dst)
        Index.ScaledCurrent |= Dst;
      if (EarlierIndexBefore & Dst)
        Index.ScaledEarlier |= Dst;
    } else if (Adds) {
      if ((BaseInDst && (ScaledCurrentBefore & Src)) ||
          (BaseInSrc && (ScaledCurrentBefore & Dst)))
        Index.CurrentRecord |= Dst;
      if ((BaseInDst && (ScaledEarlierBefore & Src)) ||
          (BaseInSrc && (ScaledEarlierBefore & Dst))) {
        Index.EarlierRecord |= Dst;
        Index.EarlierRecordSources[Instruction.Dst] =
            BaseInDst ? ScaledEarlierBefore & Src : ScaledEarlierBefore & Dst;
      }
    } else if (Instruction.Op == Operation::Load) {
      if (LoadsArrayBaseSpill)
        Index.ArrayBaseRegisters |= Dst;
      if (LoadsFreshFirstSpill)
        Index.FreshFirstRegisters |= Dst;
      if (LoadsEarlierFirst) {
        Index.FirstBox |= Dst;
        Index.FirstEarlierScale =
            EarlierRecordSourcesBefore[Instruction.Src] & ~Dst;
        Index.SecondBox = 0;
        Index.PairedEarlier = false;
        Index.BorrowFirstUpdated = Index.BorrowSecondUpdated = false;
      }
      if (LoadsEarlierSecond) {
        Index.SecondBox |= Dst;
        Index.PairedEarlier = Index.FirstBox != 0;
      }
      if (LoadsFirstCount)
        Index.FirstCount |= Dst;
      if (LoadsSecondCount)
        Index.SecondCount |= Dst;
    } else if (Instruction.Op == Operation::Add &&
               Instruction.Form == OperandForm::DstImm &&
               Instruction.Width == kDoubleWordBitWidth &&
               normalizeImmediate(Instruction.Immediate,
                                  Instruction.Semantics.Immediate) == 1) {
      if (FirstCountBefore & Dst)
        Index.FirstNextCount |= Dst;
      if (SecondCountBefore & Dst)
        Index.SecondNextCount |= Dst;
    }
    if (!Index.FirstBox || !Index.SecondBox)
      Index.PairedEarlier = false;
  }
  if (State.CheckedIndex && State.CheckedIndex->ArrayBase &&
      State.ValidatedInputLayoutIntact &&
      Instruction.Semantics.WritesDestination) {
    auto &Index = *State.CheckedIndex;
    const uint16_t Dst = registerBit(Instruction.Dst);
    const uint16_t Src = registerBit(Instruction.Src);
    Index.KeyPointer &= ~Dst;
    if (Instruction.Op == Operation::Mov &&
        Instruction.Form == OperandForm::DstSrc &&
        Instruction.Width == kDoubleWordBitWidth && (KeyPointerBefore & Src)) {
      Index.KeyPointer |= Dst;
    } else if (LoadsEarlierKeyPointer) {
      Index.KeyPointer |= Dst;
    } else if (Instruction.Op == Operation::Add &&
               Instruction.Form == OperandForm::DstImm &&
               Instruction.Width == kDoubleWordBitWidth && OriginalBefore &&
               (HeaderAddressBefore & Dst) &&
               normalizeImmediate(Instruction.Immediate,
                                  Instruction.Semantics.Immediate) ==
                   getAccountFieldInfo(AccountABI::V1, AccountField::Key)
                       ->Offset) {
      Index.KeyPointer |= Dst;
    }
    Index.InputPointer &= ~Dst;
    if (Instruction.Op == Operation::Mov &&
        Instruction.Form == OperandForm::DstSrc &&
        Instruction.Width == kDoubleWordBitWidth &&
        (InputPointerBefore & Src)) {
      Index.InputPointer |= Dst;
    } else if (Instruction.Op == Operation::Load &&
               (LoadsEarlierInputPointer || LoadsInputPointerSpill)) {
      Index.InputPointer |= Dst;
    } else if (Instruction.Op == Operation::Add &&
               Instruction.Form == OperandForm::DstImm &&
               Instruction.Width == kDoubleWordBitWidth && OriginalBefore &&
               (HeaderAddressBefore & Dst) &&
               normalizeImmediate(Instruction.Immediate,
                                  Instruction.Semantics.Immediate) == 40 &&
               accountFixedSize(AccountABI::V1) >= 48) {
      // +40..+47 lies within every checked original account header.
      Index.InputPointer |= Dst;
    }
  }
  if (State.CheckedIndex && Instruction.Op == Operation::Store) {
    const bool StoresCurrent =
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (CurrentIndexBefore & registerBit(Instruction.Src));
    const bool StoresNext = Instruction.Form == OperandForm::StoreReg &&
                            Instruction.Width == kDoubleWordBitWidth &&
                            (NextIndexBefore & registerBit(Instruction.Src));
    const bool StoresEarlier =
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (EarlierIndexBefore & registerBit(Instruction.Src));
    const bool StoresFreshFirst =
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (FreshFirstBefore & registerBit(Instruction.Src));
    const bool StoresArrayBase =
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (ArrayBaseBefore & registerBit(Instruction.Src));
    const bool StoresInputPointer =
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (InputPointerBefore & registerBit(Instruction.Src));
    const auto UpdateSpills = [&](StoredRegisterMemory &Spills, bool Stores) {
      if (!Stores && Spills.empty())
        return;
      if ((CertifiedHeapObjectWrite || StoresCurrentOriginalLength) &&
          Spills.wordCount() != 0) {
        bool AllStackCells = true;
        Spills.visitScalarCells([&](const RegisterValue &Address,
                                    unsigned Width, const ProvenValueSet &) {
          AllStackCells &=
              Address.ValueKind == RegisterValue::Kind::StackAddress &&
              Address.Value >= kStackStart &&
              Address.Value <= kStackStart + kMemoryRegionSize - Width;
        });
        if (AllStackCells) {
          // The checked box/record write stays in the heap; the checked
          // original-length write stays in the input region. Concrete stack
          // cells survive either write even when manual frames lack a numeric
          // translation bound for the generic scratch invalidator.
          return;
        }
      }
      storeSpillMarker(Instruction, State.Registers[Instruction.Dst],
                       Stores ? std::optional<uint64_t>(1) : std::nullopt,
                       Spills, Program.ExecutableImage);
    };
    UpdateSpills(State.CheckedIndex->CurrentSpills, StoresCurrent);
    UpdateSpills(State.CheckedIndex->NextSpills, StoresNext);
    UpdateSpills(State.CheckedIndex->EarlierSpills, StoresEarlier);
    UpdateSpills(State.CheckedIndex->ArrayBaseSpills, StoresArrayBase);
    UpdateSpills(State.CheckedIndex->FreshFirstSpills, StoresFreshFirst);
    UpdateSpills(State.CheckedIndex->InputPointerSpills, StoresInputPointer);
  }
  if (State.CheckedIndex && State.ValidatedInputLayoutIntact &&
      Instruction.Semantics.WritesDestination) {
    auto &Cursor = *State.CheckedIndex;
    const uint16_t Dst = registerBit(Instruction.Dst);
    const uint16_t Src = registerBit(Instruction.Src);
    const bool Copy = Instruction.Op == Operation::Mov &&
                      Instruction.Form == OperandForm::DstSrc &&
                      Instruction.Width == kDoubleWordBitWidth;
    const bool AddRegister = Instruction.Op == Operation::Add &&
                             Instruction.Form == OperandForm::DstSrc &&
                             Instruction.Width == kDoubleWordBitWidth;
    const bool AddImmediate = Instruction.Op == Operation::Add &&
                              Instruction.Form == OperandForm::DstImm &&
                              Instruction.Width == kDoubleWordBitWidth;
    const bool AndImmediate = Instruction.Op == Operation::And &&
                              Instruction.Form == OperandForm::DstImm &&
                              Instruction.Width == kDoubleWordBitWidth;
    const auto IsInputBase = [&](unsigned R) {
      return State.Registers[R].singleton() ==
             RegisterValue{RegisterValue::Kind::Constant, kInputStart, 0};
    };
    Cursor.HeaderOffset &= ~Dst;
    Cursor.HeaderAddress &= ~Dst;
    Cursor.Marker &= ~Dst;
    const uint16_t PreviousDataAddress = Cursor.DataAddress;
    Cursor.DataAddress &= ~Dst;
    Cursor.DataLength &= ~Dst;
    Cursor.OffsetPlusLength &= ~Dst;
    Cursor.OffsetBeforeAlign &= ~Dst;
    Cursor.OffsetAligned &= ~Dst;
    Cursor.BeforeNextEight &= ~Dst;
    Cursor.NextHeaderOffset &= ~Dst;
    if (Copy) {
      if (HeaderOffsetBefore & Src)
        Cursor.HeaderOffset |= Dst;
      if (HeaderAddressBefore & Src)
        Cursor.HeaderAddress |= Dst;
      if (MarkerBefore & Src)
        Cursor.Marker |= Dst;
      if (DataLengthBefore & Src)
        Cursor.DataLength |= Dst;
      if (PreviousDataAddress & Src)
        Cursor.DataAddress |= Dst;
      if (OffsetPlusLengthBefore & Src)
        Cursor.OffsetPlusLength |= Dst;
      if (OffsetBeforeAlignBefore & Src)
        Cursor.OffsetBeforeAlign |= Dst;
      if (OffsetAlignedBefore & Src)
        Cursor.OffsetAligned |= Dst;
      if (BeforeNextEightBefore & Src)
        Cursor.BeforeNextEight |= Dst;
      if (NextHeaderOffsetBefore & Src)
        Cursor.NextHeaderOffset |= Dst;
    } else if (Instruction.Op == Operation::Mov &&
               Instruction.Form == OperandForm::DstImm &&
               Instruction.Width == kDoubleWordBitWidth && Cursor.First &&
               normalizeImmediate(Instruction.Immediate,
                                  Instruction.Semantics.Immediate) ==
                   firstAccountOffset()) {
      Cursor.HeaderOffset |= Dst;
    } else if (AddRegister) {
      if (((HeaderOffsetBefore & Dst) && IsInputBase(Instruction.Src)) ||
          ((HeaderOffsetBefore & Src) && IsInputBase(Instruction.Dst)))
        Cursor.HeaderAddress |= Dst;
      if (Cursor.Original && (HeaderOffsetBefore & Dst) &&
          (DataLengthBefore & Src))
        Cursor.OffsetPlusLength |= Dst;
    } else if (AddImmediate) {
      const uint64_t Amount = normalizeImmediate(
          Instruction.Immediate, Instruction.Semantics.Immediate);
      if (Cursor.Original && (HeaderAddressBefore & Dst) &&
          Amount == accountFixedSize(AccountABI::V1))
        Cursor.DataAddress |= Dst;
      if ((OffsetPlusLengthBefore & Dst) &&
          Amount == accountFixedSize(AccountABI::V1) + kMaxAccountDataIncrease +
                        kSerializedInputAlignment - 1)
        Cursor.OffsetBeforeAlign |= Dst;
      if ((BeforeNextEightBefore & Dst) && Amount == kSerializedInputAlignment)
        Cursor.NextHeaderOffset |= Dst;
    } else if (AndImmediate && Cursor.Original &&
               (OffsetBeforeAlignBefore & Dst) &&
               normalizeImmediate(Instruction.Immediate,
                                  Instruction.Semantics.Immediate) ==
                   ~uint64_t{kSerializedInputAlignment - 1}) {
      Cursor.OffsetAligned |= Dst;
      Cursor.BeforeNextEight |= Dst;
    } else if (Instruction.Op == Operation::Load) {
      if (LoadsValidatedMarker) {
        Cursor.Marker |= Dst;
        Cursor.Original = Cursor.Duplicate = false;
      }
      if (LoadsValidatedDataLength)
        Cursor.DataLength |= Dst;
    }
  }
  if (Instruction.Op == Operation::Store &&
      State.ValidatedInputCountWordIntact) {
    const bool StoresCount =
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (CountCarriersBefore & registerBit(Instruction.Src));
    if (StoresCount || !State.ValidatedAccountCountSpills.empty()) {
      storeSpillMarker(Instruction, State.Registers[Instruction.Dst],
                       StoresCount ? std::optional<uint64_t>(1) : std::nullopt,
                       State.ValidatedAccountCountSpills,
                       Program.ExecutableImage);
    }
  }
  const bool Copy = Instruction.Op == Operation::Mov &&
                    Instruction.Form == OperandForm::DstSrc &&
                    Instruction.Width == kDoubleWordBitWidth;
  bool Nonzero =
      (Copy && (State.NonzeroRegisters & registerBit(Instruction.Src))) ||
      guardedProductIsNonzero(Instruction, State);
  if (Instruction.Op == Operation::Load &&
      Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth &&
      !State.NonzeroSpills.empty())
    Nonzero = llvm::all_of(
        possibleValues(State.Registers[Instruction.Src]),
        [&](const auto &Base) {
          const auto Address = memoryAddress(Base, Instruction.Offset);
          return Address &&
                 State.NonzeroSpills.readValues(*Address).singleton() ==
                     RegisterValue{RegisterValue::Kind::Constant, 1, 0};
        });
  if (Instruction.Op == Operation::Store) {
    const bool StoresNonzero =
        Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        (State.NonzeroRegisters & registerBit(Instruction.Src));
    if (StoresNonzero || !State.NonzeroSpills.empty()) {
      storeSpillMarker(Instruction, State.Registers[Instruction.Dst],
                       StoresNonzero ? std::optional<uint64_t>(1)
                                     : std::nullopt,
                       State.NonzeroSpills, Program.ExecutableImage);
    }
  }
  const bool Positive =
      Copy && State.Predicate &&
      (State.Predicate->Positive & registerBit(Instruction.Src));
  const bool Negative =
      Copy && State.Predicate &&
      (State.Predicate->Negative & registerBit(Instruction.Src));
  const bool Left =
      Copy && State.Predicate &&
      (State.Predicate->LeftAliases & registerBit(Instruction.Src));
  const bool Right =
      Copy && State.Predicate &&
      (State.Predicate->RightAliases & registerBit(Instruction.Src));
  State.forgetScalarRegisters(instructionDependencies(Instruction).Writes);
  if (State.Predicate) {
    if (Positive)
      State.Predicate->Positive |= registerBit(Instruction.Dst);
    if (Negative)
      State.Predicate->Negative |= registerBit(Instruction.Dst);
    if (Left)
      State.Predicate->LeftAliases |= registerBit(Instruction.Dst);
    if (Right)
      State.Predicate->RightAliases |= registerBit(Instruction.Dst);
  }
  if (Nonzero)
    State.NonzeroRegisters |= registerBit(Instruction.Dst);
  if (Instruction.Call != CallKind::None) {
    State.Predicate.reset();
    if (Instruction.Call == CallKind::Syscall &&
        (!Instruction.Syscall ||
         !preservesCallerMemory(Instruction.Syscall->ID))) {
      State.NonzeroSpills.clear();
      State.ValidatedAccountCountSpills.clear();
    }
  }
  const auto OriginAddress = [&](unsigned Register) {
    RegisterState Entry{};
    Entry[0] = State.Origins[Register].singleton();
    return substituteOrigin(
        {RegisterValue::Kind::StackAddress, 1, Instruction.Offset}, Entry,
        Program);
  };
  const bool ScalarLoad = Instruction.Op == Operation::Load;
  const auto LoadedOrigin =
      ScalarLoad ? State.Postconditions.read(OriginAddress(Instruction.Src),
                                             Instruction.Width / kBitsPerByte)
                 : ProvenValueSet{};
  const RegisterState Registers = State.scalarRegisters();
  if (Instruction.Op == Operation::Store) {
    ProvenValueSet StoredOrigin =
        Instruction.Form == OperandForm::StoreReg
            ? State.Origins[Instruction.Src]
            : ProvenValueSet(RegisterValue{
                  RegisterValue::Kind::Constant,
                  normalizeImmediate(Instruction.Immediate,
                                     Instruction.Semantics.Immediate),
                  0});
    // Only literal actual values can replace lost formal origins. A frame
    // coordinate must remain relative to an entry input during composition.
    if (StoredOrigin.unknown() &&
        std::all_of(State.Registers[Instruction.Src].values().begin(),
                    State.Registers[Instruction.Src].values().end(),
                    [](const auto &Value) {
                      return Value.ValueKind == RegisterValue::Kind::Constant ||
                             Value.ValueKind ==
                                 RegisterValue::Kind::UnsignedRange ||
                             Value.ValueKind ==
                                 RegisterValue::Kind::SymbolicAddress;
                    }))
      StoredOrigin = State.Registers[Instruction.Src];
    if (StoredOrigin.unknown() && Instruction.Form == OperandForm::StoreReg &&
        Instruction.Width == kDoubleWordBitWidth &&
        State.InputExpressions[Instruction.Src])
      State.Postconditions.storeExpression(
          OriginAddress(Instruction.Dst),
          *State.InputExpressions[Instruction.Src], &Program,
          CapturedAddresses.get());
    else
      State.Postconditions.store(OriginAddress(Instruction.Dst),
                                 Instruction.Width / kBitsPerByte, StoredOrigin,
                                 &Program, CapturedAddresses.get());
    MedInstruction Store = Instruction;
    if (Store.Form == OperandForm::StoreReg)
      Store.Src = Store.Dst == 0 ? 1 : 0;
    applyStoreAlternatives(Store, Registers, State.Registers[Instruction.Dst],
                           StoredOrigin, State.OriginScratch,
                           Program.ExecutableImage);
  } else if (Instruction.Call != CallKind::None) {
    const bool Mutates = Instruction.Call != CallKind::Syscall ||
                         !Instruction.Syscall ||
                         !preservesCallerMemory(Instruction.Syscall->ID);
    const auto Length = State.Registers[3].singleton();
    const bool Copy =
        Instruction.Syscall && (Instruction.Syscall->ID == Syscall::Memcpy ||
                                Instruction.Syscall->ID == Syscall::Memmove);
    const bool Fill =
        Instruction.Syscall && Instruction.Syscall->ID == Syscall::Memset;
    const bool KnownTransfer =
        (Copy || Fill) && Length.ValueKind == RegisterValue::Kind::Constant &&
        Length.Value <= kMaxModeledScratchBytes;
    const auto DestinationOrigin = State.Origins[1].singleton();
    if (KnownTransfer && Copy)
      State.Postconditions.copyFrom(State.Origins[2].singleton(),
                                    DestinationOrigin, Length.Value, Program);
    else if (Mutates)
      State.Postconditions.clear();
    MachineState OriginMemory{Registers, std::move(State.OriginScratch)};
    applyTransfer(Instruction, OriginMemory, Program.ExecutableImage,
                  ScratchLoadPolicy::ProvenValues);
    State.OriginScratch = std::move(OriginMemory.Scratch);
    State.OriginScratch.Memory.clear();
    if (KnownTransfer) {
      const auto Destination = memoryAddress(Registers[1]);
      State.OriginScratch.Values.visitScalarCells(
          [&](const RegisterValue &Address, unsigned Width,
              const ProvenValueSet &Value) {
            if (!Destination || Address.ValueKind != Destination->ValueKind ||
                (Address.ValueKind == RegisterValue::Kind::SymbolicAddress &&
                 Address.Value != Destination->Value))
              return;
            const uint64_t Delta =
                Address.ValueKind == RegisterValue::Kind::SymbolicAddress
                    ? static_cast<uint64_t>(Address.Offset) -
                          static_cast<uint64_t>(Destination->Offset)
                    : Address.Value - Destination->Value;
            if (Delta >= Length.Value || Width > Length.Value - Delta)
              return;
            RegisterState Entry{};
            Entry[0] = DestinationOrigin;
            State.Postconditions.store(
                substituteOrigin({RegisterValue::Kind::StackAddress, 1,
                                  static_cast<int64_t>(Delta)},
                                 Entry, Program),
                Width, Value, &Program, CapturedAddresses.get());
          });
    }
  }
  if (Instruction.Call != CallKind::None) {
    for (unsigned R = 0; R < callClobberedRegisterCount(Instruction.Call);
         ++R) {
      State.Origins[R] = {};
      State.InputExpressions[R].reset();
    }
  } else if (Instruction.Semantics.WritesDestination) {
    if (Instruction.Op == Operation::Load) {
      State.Origins[Instruction.Dst] = loadOrigin(Instruction, State);
      if (State.Origins[Instruction.Dst].unknown())
        State.Origins[Instruction.Dst] = LoadedOrigin;
    } else {
      State.Origins[Instruction.Dst] =
          registerResult(Instruction, State.Origins, Program.ExecutableImage,
                         *CapturedAddresses);
    }
  }
  if (Instruction.Op == Operation::Store) {
    // Both lanes use the canonical store owner over complete alternatives.
    // Alias invalidation and full-width pointer tags are not reimplemented.
    const auto *Prefix =
        State.CompletedPrefix ? &*State.CompletedPrefix : nullptr;
    const bool WritesNewAllocation =
        Prefix && Prefix->writeInsideCurrentAllocation(
                      State.Registers[Instruction.Dst], Instruction.Offset,
                      Instruction.Width / kBitsPerByte);
    const bool WritesCompletedBox =
        Prefix && Prefix->HeapBelowArray && Instruction.Offset >= 0 &&
        (Prefix->writeInsideCheckedFirstBox(Instruction.Dst, Instruction.Offset,
                                            Instruction.Width / kBitsPerByte) ||
         (Prefix->SecondBoxRegisters & registerBit(Instruction.Dst) &&
          uint64_t(Instruction.Offset) <= 40 &&
          Instruction.Width / kBitsPerByte <=
              40 - uint64_t(Instruction.Offset)) ||
         (Prefix->SecondBoxBorrowRegisters & registerBit(Instruction.Dst) &&
          uint64_t(Instruction.Offset) <= 24 &&
          Instruction.Width / kBitsPerByte <=
              24 - uint64_t(Instruction.Offset)));
    const bool WritesBelowSaved =
        Prefix && Prefix->HeapBelowArray &&
        Prefix->BoundedBelowSavedCapture != 0 &&
        (Prefix->BoundedBelowSavedRegisters & registerBit(Instruction.Dst)) &&
        Instruction.Offset >= 0 &&
        uint64_t(Instruction.Offset) <= kBoundedAllocationBytes &&
        Instruction.Width / kBitsPerByte <=
            kBoundedAllocationBytes - uint64_t(Instruction.Offset);
    const bool WritesLaterAllocation =
        Prefix && !Prefix->AllocationOrders.empty() &&
        Prefix->writeInsideAllocation(State.Registers[Instruction.Dst],
                                      Instruction.Offset,
                                      Instruction.Width / kBitsPerByte);
    const bool WritesBoundedStack =
        Prefix && Prefix->writeWithinBoundedStack(
                      State.Registers[Instruction.Dst], Instruction.Offset,
                      Instruction.Width / kBitsPerByte, State.Scratch.Values);
    const auto CertifiedDisjoint = [&](const StoredRegisterMemory &Facts,
                                       const RegisterValue &Cell,
                                       unsigned Width) {
      const bool PreservesExistingCells =
          WritesNewAllocation || WritesCompletedBox || WritesBelowSaved ||
          WritesLaterAllocation;
      if (!PreservesExistingCells && !WritesBoundedStack)
        return false;
      if (PreservesExistingCells &&
          Cell.ValueKind == RegisterValue::Kind::StackAddress &&
          Cell.Value >= kStackStart &&
          Cell.Value <= kStackStart + kMemoryRegionSize - Width)
        if (const auto Translation = Facts.frameTranslationBound())
          if (*Translation <=
              kStackStart + kMemoryRegionSize - Width - Cell.Value)
            return true;
      // Every initialized box was allocated before the completed parser
      // output. Every later checked downward bump is below those boxes,
      // including an allocation saved before another fresh bump.
      const bool StackCandidate =
          WritesBoundedStack && Width == sizeof(uint64_t) &&
          Facts.readValues(Cell, Width).singleton().ValueKind ==
              RegisterValue::Kind::SymbolicAddress &&
          llvm::any_of(Prefix->AllocationOrders,
                       [&](const auto &Fact) {
                         return Fact.EarlierCapture == Cell.Value;
                       }) &&
          Prefix->cellInSavedAllocation(Cell.Value, Cell, Width);
      uint64_t StackSavedMinimumBytes = 0;
      if (StackCandidate) {
        for (const auto &Saved : Prefix->SavedAllocations)
          if (Saved.Capture == Cell.Value)
            StackSavedMinimumBytes =
                std::max(StackSavedMinimumBytes, Saved.MinimumBytes);
      }
      const bool StackSeparated =
          StackCandidate && StackSavedMinimumBytes >= kBoundedAllocationBytes;
      return (WritesNewAllocation &&
              Prefix->savedCellAboveCurrentAllocation(Cell, Width)) ||
             (WritesBelowSaved &&
              Prefix->writeBelowSavedAllocationCell(
                  Prefix->BoundedBelowSavedCapture, Cell, Width)) ||
             (WritesLaterAllocation &&
              Prefix->writeInLaterAllocation(
                  State.Registers[Instruction.Dst], Instruction.Offset,
                  Instruction.Width / kBitsPerByte, Cell, Width)) ||
             StackSeparated ||
             (WritesCompletedBox &&
              Prefix->writeInsideAllocation(ProvenValueSet(Cell), 0, Width));
    };
    applyStoreAlternatives(Instruction, Registers,
                           State.Registers[Instruction.Dst],
                           State.Registers[Instruction.Src], State.Scratch,
                           Program.ExecutableImage, CertifiedDisjoint);

    SeedEmptyPrefix();
    return;
  }
  if (Instruction.Call != CallKind::None) {
    const auto *Prefix = CopyCertificate         ? CopyCertificate
                         : State.CompletedPrefix ? &*State.CompletedPrefix
                                                 : nullptr;
    const auto Length = State.Registers[3].singleton();
    const bool CheckedTransfer =
        Prefix && Instruction.Call == CallKind::Syscall &&
        Instruction.Syscall &&
        (Instruction.Syscall->ID == Syscall::Memcpy ||
         Instruction.Syscall->ID == Syscall::Memmove ||
         Instruction.Syscall->ID == Syscall::Memset) &&
        Length.ValueKind == RegisterValue::Kind::Constant &&
        Length.Value != 0 && Length.Value <= kMaxModeledScratchBytes;
    const bool WritesNewAllocation =
        CheckedTransfer && Prefix->writeInsideCurrentAllocation(
                               State.Registers[1], 0, Length.Value);
    const bool WritesBelowSaved =
        CheckedTransfer && Prefix->HeapBelowArray &&
        Prefix->BoundedBelowSavedCapture != 0 &&
        (Prefix->BoundedBelowSavedRegisters & registerBit(1)) &&
        Length.Value <= kBoundedAllocationBytes;
    const bool WritesLaterAllocation =
        CheckedTransfer && !Prefix->AllocationOrders.empty() &&
        Prefix->writeInsideAllocation(State.Registers[1], 0, Length.Value);
    const auto CertifiedDisjoint = [&](const StoredRegisterMemory &,
                                       const RegisterValue &Cell,
                                       unsigned Width) {
      return (WritesNewAllocation &&
              Prefix->savedCellAboveCurrentAllocation(Cell, Width)) ||
             (WritesBelowSaved &&
              Prefix->writeBelowSavedAllocationCell(
                  Prefix->BoundedBelowSavedCapture, Cell, Width)) ||
             (WritesLaterAllocation &&
              Prefix->writeInLaterAllocation(State.Registers[1], 0,
                                             Length.Value, Cell, Width));
    };
    MachineState Scalar{Registers, std::move(State.Scratch)};
    applyTransfer(Instruction, Scalar, Program.ExecutableImage,
                  ScratchLoadPolicy::ProvenValues, CertifiedDisjoint);
    State.Scratch = std::move(Scalar.Scratch);
    State.Scratch.Memory.clear();
    for (unsigned R = 0; R < callClobberedRegisterCount(Instruction.Call); ++R)
      State.Registers[R] = {};
    return;
  }
  if (!Instruction.Semantics.WritesDestination)
    return;
  if (ScalarLoad) {
    State.Registers[Instruction.Dst] = loadTypedValue(
        Instruction, State.Registers[Instruction.Src], State.Scratch.Values);
    if (RecordPointerWitnesses &&
        (State.Registers[Instruction.Dst].unknown() ||
         State.Registers[Instruction.Dst].singleton().ValueKind ==
             RegisterValue::Kind::UnsignedRange)) {
      State.Registers[Instruction.Dst] = *RecordPointerWitnesses;
      State.Origins[Instruction.Dst] = *RecordPointerWitnesses;
    }
    if (State.Registers[Instruction.Dst].unknown() &&
        std::all_of(LoadedOrigin.values().begin(), LoadedOrigin.values().end(),
                    [](const auto &Value) {
                      return Value.ValueKind == RegisterValue::Kind::Constant ||
                             Value.ValueKind ==
                                 RegisterValue::Kind::UnsignedRange ||
                             Value.ValueKind ==
                                 RegisterValue::Kind::SymbolicAddress;
                    }))
      State.Registers[Instruction.Dst] = LoadedOrigin;
    // A successful narrow load is zero-extended even when its bytes are
    // unknown. Keep the type bound after the exact memory/origin lookups;
    // it supplies no address identity and cannot replace a stronger fact.
    if (State.Registers[Instruction.Dst].unknown() &&
        Instruction.Semantics.MemoryWidth < kDoubleWordBitWidth)
      State.Registers[Instruction.Dst] = unsignedRangeValue(
          {0, (uint64_t{1} << Instruction.Semantics.MemoryWidth) - 1});
    if (State.ValidatedInputBytesIntact && State.ValidatedInputHasAccount &&
        Program.RuntimeAccountABI == AccountABI::V1 && LoadAddress) {
      const uint64_t Header = kInputStart + firstAccountOffset();
      bool Refined = false;
      if (*LoadAddress == Header &&
          Instruction.Semantics.MemoryWidth == kBitsPerByte) {
        State.Registers[Instruction.Dst] = RegisterValue{
            RegisterValue::Kind::Constant, kMaxInstructionAccountCount, 0};
        Refined = true;
      } else if (*LoadAddress ==
                     Header + getAccountFieldInfo(AccountABI::V1,
                                                  AccountField::DataLen)
                                  ->Offset &&
                 Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth) {
        const bool AlreadyWithinLimit = llvm::all_of(
            possibleValues(State.Registers[Instruction.Dst]),
            [&](const RegisterValue &Value) {
              const auto Bounds = State.Scratch.Values.valueRange(Value);
              return Bounds && Bounds->Upper <= kMaxProgramAccountDataSize;
            });
        if (!AlreadyWithinLimit) {
          State.Registers[Instruction.Dst] =
              unsignedRangeValue({0, kMaxProgramAccountDataSize});
          Refined = true;
        }
      }
      if (Refined) {
        State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
        State.InputExpressions[Instruction.Dst].reset();
      }
    }
    if (LoadsValidatedBoolean || LoadsEarlierBoolean) {
      const bool AlreadyBoolean =
          llvm::all_of(possibleValues(State.Registers[Instruction.Dst]),
                       [&](const RegisterValue &Value) {
                         const auto Bounds =
                             State.Scratch.Values.valueRange(Value);
                         return Bounds && Bounds->Upper <= 1;
                       });
      if (!AlreadyBoolean) {
        State.Registers[Instruction.Dst] = unsignedRangeValue({0, 1});
        State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
        State.InputExpressions[Instruction.Dst].reset();
      }
    }
    if (LoadsValidatedDataLength) {
      const bool AlreadyWithinLimit = llvm::all_of(
          possibleValues(State.Registers[Instruction.Dst]),
          [&](const RegisterValue &Value) {
            const auto Bounds = State.Scratch.Values.valueRange(Value);
            return Bounds && Bounds->Upper <= kMaxProgramAccountDataSize;
          });
      if (!AlreadyWithinLimit) {
        State.Registers[Instruction.Dst] =
            unsignedRangeValue({0, kMaxProgramAccountDataSize});
        State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
        State.InputExpressions[Instruction.Dst].reset();
      }
    }
    if (LoadsEmptyTailLength) {
      State.Registers[Instruction.Dst] =
          unsignedRangeValue({0, kMaxInstructionDataSize});
      State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
      State.InputExpressions[Instruction.Dst].reset();
    }
  } else {
    State.Registers[Instruction.Dst] = registerResult(
        Instruction, State.Registers, Program.ExecutableImage,
        *CapturedAddresses, &State.Scratch.Values, PairwiseRanges);
  }
  if (CompletedRecordFieldBound) {
    const bool AlreadyBounded = llvm::all_of(
        possibleValues(State.Registers[Instruction.Dst]),
        [&](const RegisterValue &Value) {
          const auto Bounds = State.Scratch.Values.valueRange(Value);
          return Bounds && Bounds->Lower >= CompletedRecordFieldBound->Lower &&
                 Bounds->Upper <= CompletedRecordFieldBound->Upper;
        });
    if (!AlreadyBounded) {
      State.Registers[Instruction.Dst] =
          unsignedRangeValue(*CompletedRecordFieldBound);
      State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
      State.InputExpressions[Instruction.Dst].reset();
    }
  }
  if (State.CheckedIndex && State.ValidatedInputCountWordIntact &&
      Instruction.Op == Operation::Mul &&
      Instruction.Form == OperandForm::DstImm &&
      Instruction.Width == kDoubleWordBitWidth &&
      ((CurrentIndexBefore | EarlierIndexBefore) &
       registerBit(Instruction.Dst))) {
    // A checked current or earlier account index is at most 254. The
    // immediate product therefore has a finite nonwrapping bound even when
    // the ordinary scalar result is unknown at a loop join.
    constexpr uint64_t MaxIndex = kMaxInstructionAccountCount - 1;
    const uint64_t Scale = normalizeImmediate(Instruction.Immediate,
                                              Instruction.Semantics.Immediate);
    if (Scale <= UINT64_MAX / MaxIndex) {
      const uint64_t Upper = MaxIndex * Scale;
      const bool AlreadyWithinLimit =
          llvm::all_of(possibleValues(State.Registers[Instruction.Dst]),
                       [&](const RegisterValue &Value) {
                         const auto Bounds =
                             State.Scratch.Values.valueRange(Value);
                         return Bounds && Bounds->Upper <= Upper;
                       });
      if (!AlreadyWithinLimit) {
        State.Registers[Instruction.Dst] = unsignedRangeValue({0, Upper});
        State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
        State.InputExpressions[Instruction.Dst].reset();
      }
    }
  }
  if (State.CheckedIndex && State.ValidatedInputLayoutIntact &&
      State.Registers[Instruction.Dst].unknown()) {
    const uint16_t Dst = registerBit(Instruction.Dst);
    if (State.CheckedIndex->HeaderOffset & Dst)
      State.Registers[Instruction.Dst] = unsignedRangeValue(
          {firstAccountOffset(), kMemoryRegionSize - sizeof(uint64_t)});
    else if (State.CheckedIndex->HeaderAddress & Dst)
      State.Registers[Instruction.Dst] = unsignedRangeValue(
          {kInputStart + firstAccountOffset(),
           kInputStart + kMemoryRegionSize - sizeof(uint64_t)});
  }
  if (LoadsEarlierFirst || LoadsEarlierSecond || LoadsFirstCount ||
      LoadsSecondCount) {
    constexpr uint64_t HeapTop = CheckedHeapTop;
    const UnsignedValueRange Certified =
        LoadsEarlierFirst
            ? UnsignedValueRange{kHeapStart + sizeof(uint64_t), HeapTop - 32}
        : LoadsEarlierSecond
            ? UnsignedValueRange{kHeapStart + sizeof(uint64_t), HeapTop - 72}
            : UnsignedValueRange{1, kMaxInstructionAccountCount - 1};
    const bool AlreadyBounded =
        llvm::all_of(possibleValues(State.Registers[Instruction.Dst]),
                     [&](const RegisterValue &Value) {
                       const auto Bounds =
                           State.Scratch.Values.valueRange(Value);
                       return Bounds && Bounds->Lower >= Certified.Lower &&
                              Bounds->Upper <= Certified.Upper;
                     });
    if (!AlreadyBounded) {
      State.Registers[Instruction.Dst] = unsignedRangeValue(Certified);
      State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
      State.InputExpressions[Instruction.Dst].reset();
    }
  }
  if (State.CheckedIndex && State.CheckedIndex->Terminal &&
      State.ValidatedInputLayoutIntact &&
      Instruction.Semantics.WritesDestination) {
    auto &Tail = *State.CheckedIndex;
    const uint16_t Dst = registerBit(Instruction.Dst);
    const uint16_t Src = registerBit(Instruction.Src);
    const bool Copy = Instruction.Op == Operation::Mov &&
                      Instruction.Form == OperandForm::DstSrc &&
                      Instruction.Width == kDoubleWordBitWidth;
    const bool AddRegister = Instruction.Op == Operation::Add &&
                             Instruction.Form == OperandForm::DstSrc &&
                             Instruction.Width == kDoubleWordBitWidth;
    Tail.TailOffset &= ~Dst;
    Tail.TailAddress &= ~Dst;
    Tail.TailLength &= ~Dst;
    Tail.InstructionDataOffset &= ~Dst;
    Tail.InstructionDataAddress &= ~Dst;
    Tail.ProgramIDOffset &= ~Dst;
    Tail.ProgramIDAddress &= ~Dst;
    if (Copy) {
      if (TailOffsetBefore & Src)
        Tail.TailOffset |= Dst;
      if (TailAddressBefore & Src)
        Tail.TailAddress |= Dst;
      if (TailLengthBefore & Src)
        Tail.TailLength |= Dst;
      if (InstructionDataOffsetBefore & Src)
        Tail.InstructionDataOffset |= Dst;
      if (ProgramIDOffsetBefore & Src)
        Tail.ProgramIDOffset |= Dst;
    } else if (AddRegister) {
      if ((InputBaseDstBefore && (TailOffsetBefore & Src)) ||
          (InputBaseSrcBefore && (TailOffsetBefore & Dst)))
        Tail.TailAddress |= Dst;
      if ((InputBaseDstBefore && (InstructionDataOffsetBefore & Src)) ||
          (InputBaseSrcBefore && (InstructionDataOffsetBefore & Dst)))
        Tail.InstructionDataAddress |= Dst;
      if ((TailLengthBefore & Dst) && (InstructionDataOffsetBefore & Src))
        Tail.ProgramIDOffset |= Dst;
      if ((InputBaseDstBefore && (ProgramIDOffsetBefore & Src)) ||
          (InputBaseSrcBefore && (ProgramIDOffsetBefore & Dst)))
        Tail.ProgramIDAddress |= Dst;
    } else if (Instruction.Op == Operation::Add &&
               Instruction.Form == OperandForm::DstImm &&
               Instruction.Width == kDoubleWordBitWidth &&
               normalizeImmediate(Instruction.Immediate,
                                  Instruction.Semantics.Immediate) ==
                   sizeof(uint64_t) &&
               (TailOffsetBefore & Dst)) {
      Tail.InstructionDataOffset |= Dst;
    } else if (LoadsTailLength) {
      Tail.TailLength |= Dst;
    }
    std::optional<UnsignedValueRange> Certified;
    if (LoadsNextIndex)
      Certified = UnsignedValueRange{0, kMaxInstructionAccountCount};
    else if (Tail.TailAddress & Dst)
      Certified = UnsignedValueRange{kInputStart + firstAccountOffset(),
                                     kInputStart + kMemoryRegionSize -
                                         sizeof(uint64_t) - kPubkeyByteCount};
    else if (Tail.TailLength & Dst)
      Certified = UnsignedValueRange{0, kMaxInstructionDataSize};
    else if (Tail.InstructionDataOffset & Dst)
      Certified = UnsignedValueRange{firstAccountOffset() + sizeof(uint64_t),
                                     kMemoryRegionSize - kPubkeyByteCount};
    else if ((Tail.InstructionDataAddress | Tail.ProgramIDAddress) & Dst)
      Certified = UnsignedValueRange{
          kInputStart + firstAccountOffset() + sizeof(uint64_t),
          kInputStart + kMemoryRegionSize - kPubkeyByteCount};
    else if (Tail.ProgramIDOffset & Dst)
      Certified = UnsignedValueRange{firstAccountOffset() + sizeof(uint64_t),
                                     kMemoryRegionSize - kPubkeyByteCount};
    if (Certified) {
      State.Registers[Instruction.Dst] = unsignedRangeValue(*Certified);
      State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
      State.InputExpressions[Instruction.Dst].reset();
    }
  }
  if (State.ValidatedInputEmpty && State.ValidatedInputLayoutIntact &&
      State.ValidatedInputCountWordIntact && !State.CheckedIndex &&
      Instruction.Op == Operation::Mov &&
      Instruction.Form == OperandForm::DstImm &&
      Instruction.Width == kDoubleWordBitWidth &&
      normalizeImmediate(Instruction.Immediate,
                         Instruction.Semantics.Immediate) ==
          firstAccountOffset()) {
    const auto CountCell =
        memoryAddress(State.Registers[kFramePointerRegister].singleton(), -16);
    if (CountCell && State.Scratch.Values.readValues(*CountCell).singleton() ==
                         RegisterValue{RegisterValue::Kind::Constant, 0, 0}) {
      State.CheckedIndex.emplace();
      State.CheckedIndex->NextSpills.setCoordinates(Coordinates);
      State.CheckedIndex->NextSpills.writeValues(
          *CountCell, RegisterValue{RegisterValue::Kind::Constant, 1, 0});
      State.CheckedIndex->Terminal = true;
      State.CheckedIndex->TailOffset = registerBit(Instruction.Dst);
    }
  }
  if (State.CheckedIndex && Instruction.Semantics.WritesDestination &&
      (State.CheckedIndex->InputPointer & registerBit(Instruction.Dst))) {
    const auto Value = State.Registers[Instruction.Dst].singleton();
    if (Value.ValueKind == RegisterValue::Kind::Unknown ||
        Value.ValueKind == RegisterValue::Kind::UnsignedRange) {
      const RegisterValue Bound = unsignedRangeValue(
          {kInputStart, kInputStart + kMemoryRegionSize - sizeof(uint64_t)});
      State.Registers[Instruction.Dst] = Bound;
      State.Origins[Instruction.Dst] = Bound;
      State.InputExpressions[Instruction.Dst].reset();
    }
  }
  if (State.CheckedIndex && Instruction.Semantics.WritesDestination &&
      (State.CheckedIndex->KeyPointer & registerBit(Instruction.Dst))) {
    const UnsignedValueRange Bound{
        kInputStart + firstAccountOffset() +
            getAccountFieldInfo(AccountABI::V1, AccountField::Key)->Offset,
        kInputStart + kMemoryRegionSize - kPubkeyByteCount};
    const bool AlreadyBounded =
        llvm::all_of(possibleValues(State.Registers[Instruction.Dst]),
                     [&](const RegisterValue &Value) {
                       const auto Range =
                           State.Scratch.Values.valueRange(Value);
                       return Range && Range->Lower >= Bound.Lower &&
                              Range->Upper <= Bound.Upper;
                     });
    if (!AlreadyBounded) {
      State.Registers[Instruction.Dst] = unsignedRangeValue(Bound);
      State.Origins[Instruction.Dst] = State.Registers[Instruction.Dst];
      State.InputExpressions[Instruction.Dst].reset();
    }
  }
  SeedEmptyPrefix();
}

// Give a loaded, checked second box an identity so its independently
// established scalar fields use the ordinary typed memory owner. A later
// write, tag join or call can invalidate them individually.
llvm::Error ContextFlow::bindCheckedBoxFields(const FunctionContext &Owner,
                                              const MedInstruction &I,
                                              ContextState &State) {
  if (!State.CompletedPrefix || !State.CompletedPrefix->BoxFields ||
      !(State.CompletedPrefix->SecondBoxRegisters & registerBit(I.Dst)) ||
      I.Op != Operation::Load || I.Semantics.MemoryWidth != kDoubleWordBitWidth)
    return llvm::Error::success();
  auto Box = State.Registers[I.Dst].singleton();
  if (Box.ValueKind == RegisterValue::Kind::UnsignedRange) {
    auto Capture =
        captureAddress(Owner.ID, I.Slot, I.Src, *unsignedValueRange(Box));
    if (!Capture)
      return Capture.takeError();
    if (State.definesCapture(Capture->Value))
      return llvm::Error::success();
    Box = *Capture;
    State.defineCapture(Box.Value);
    State.Registers[I.Dst] = Box;
    State.Origins[I.Dst] = Box;
  }
  for (const auto &[Offset, Field, Bounds] :
       {std::tuple<unsigned, CheckedBoxField, UnsignedValueRange>{
            16, BorrowZero, {0, 0}},
        {24, DataInInput, {kInputStart, kInputStart + kMemoryRegionSize - 1}},
        {32, LengthBounded, {0, kMaxProgramAccountDataSize}}}) {
    const auto Address = memoryAddress(Box, Offset);
    if (!Address || !(State.CompletedPrefix->BoxFields & Field))
      continue;
    const auto &Stored = State.Scratch.Values.readValues(*Address);
    if (!Stored.unknown() &&
        llvm::all_of(Stored.values(), [&](RegisterValue Value) {
          const auto Range = State.Scratch.Values.valueRange(Value);
          return Range && Bounds.Lower <= Range->Lower &&
                 Range->Upper <= Bounds.Upper;
        }))
      continue;
    State.Scratch.Values.writeValues(*Address, unsignedRangeValue(Bounds));
  }
  return llvm::Error::success();
}

llvm::Error ContextFlow::transferCaptured(const FunctionContext &Owner,
                                          const MedInstruction &Instruction,
                                          ContextState &State,
                                          MissingRegisters *Missing,
                                          CaptureBinding Bind) {
  const auto Base = State.Registers[Instruction.Dst].singleton();
  const auto Mask =
      Instruction.Form == OperandForm::DstImm
          ? RegisterValue{RegisterValue::Kind::Constant,
                          normalizeImmediate(Instruction.Immediate,
                                             Instruction.Semantics.Immediate),
                          0}
          : State.Registers[Instruction.Src].singleton();
  std::optional<RegisterValue> Aligned;
  if (Instruction.Op == Operation::And &&
      Instruction.Width == kDoubleWordBitWidth &&
      Base.ValueKind == RegisterValue::Kind::SymbolicAddress &&
      Mask.ValueKind == RegisterValue::Kind::Constant && Mask.Value &&
      Mask.Value != UINT64_MAX && std::has_single_bit(~Mask.Value + 1)) {
    const auto Result =
        registerResult(Instruction, State.Registers, Program.ExecutableImage,
                       *CapturedAddresses, &State.Scratch.Values)
            .singleton();
    if (Result.ValueKind == RegisterValue::Kind::UnsignedRange) {
      auto Capture = captureAddress(Owner.ID, Instruction.Slot, Base.Value,
                                    *unsignedValueRange(Result));
      if (!Capture)
        return Capture.takeError();
      if (Bind) {
        Capture = Bind(*Capture);
        if (!Capture)
          return Capture.takeError();
      }
      Aligned = *Capture;
    }
  }
  transfer(Instruction, State, Missing, true);
  if (Aligned) {
    // Clearing k low bits subtracts a value in [0, 2^k-1]. Keep this modular
    // relation, not an assumed alignment/freshness of the incoming pointer.
    State.Registers[Instruction.Dst] = *Aligned;
    State.Origins[Instruction.Dst] = *Aligned;
    State.Scratch.Values.refineCapturedDifference(
        *Aligned, Base, {uint64_t{0} - ~Mask.Value, 0});
    State.defineCapture(Aligned->Value);
  }
  return llvm::Error::success();
}

void ContextFlow::refineOrigins(const FunctionContext &Context,
                                ContextState &State) {
  const auto Frame = Context.Input.Registers[kFramePointerRegister].singleton();
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    std::optional<ProvenValueSet> FrameOrigins;
    if (Frame.ValueKind == RegisterValue::Kind::StackAddress)
      for (const auto &Value : State.Registers[R].values()) {
        int64_t Offset;
        // Translate every actual frame alternative to the owning entry frame.
        // A different base or overflowing displacement must not leave a
        // partial set of origins that omits a possible memory access.
        if (Value.ValueKind != RegisterValue::Kind::StackAddress ||
            Value.Value != Frame.Value ||
            llvm::SubOverflow(Value.Offset, Frame.Offset, Offset)) {
          FrameOrigins.reset();
          break;
        }
        const RegisterValue Origin{RegisterValue::Kind::StackAddress,
                                   kRegisterCount, Offset};
        if (FrameOrigins)
          FrameOrigins->join(Origin);
        else
          FrameOrigins = Origin;
      }
    if (FrameOrigins) {
      State.Origins[R] = *FrameOrigins;
      continue;
    }
    const auto Value = State.Registers[R].singleton();
    if (State.Origins[R].unknown() &&
        (Value.ValueKind == RegisterValue::Kind::Constant ||
         Value.ValueKind == RegisterValue::Kind::UnsignedRange ||
         Value.ValueKind == RegisterValue::Kind::SymbolicAddress)) {
      State.Origins[R] = Value;
    } else if (State.Registers[R].unknown()) {
      const auto Origin =
          substituteOrigins(State.Origins[R], Context.Input.Registers, Program);
      if (!Origin.unknown())
        State.Registers[R] = Origin;
    }
  }
}

llvm::Expected<std::array<std::optional<RegisterValue>, kRegisterCount>>
ContextFlow::unchangedLoadedCells(const MedBlock &Block, uint16_t Registers,
                                  const ContextState &State) {
  std::array<std::optional<RegisterValue>, kRegisterCount> Cells;
  std::array<unsigned, kRegisterCount> Carriers;
  for (unsigned R = 0; R < kRegisterCount; ++R)
    Carriers[R] = R;
  uint16_t Changed = 0;
  // All carriers share one bounded walk. A store/call ends the memory epoch;
  // a changed load base cannot use its current register value.
  for (size_t Slot = Block.EndSlot - 1; Registers && Slot > Block.StartSlot;) {
    const auto *Instruction = Index.find(--Slot);
    if (!Instruction)
      continue;
    if (auto Error = visit())
      return Error;
    if (Instruction->Call != CallKind::None ||
        Instruction->Op == Operation::Store)
      break;
    if (!Instruction->Semantics.WritesDestination)
      continue;
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      if (!(Registers & registerBit(R)) || Instruction->Dst != Carriers[R])
        continue;
      if (Instruction->Op == Operation::Mov &&
          Instruction->Form == OperandForm::DstSrc &&
          Instruction->Width == kDoubleWordBitWidth) {
        Carriers[R] = Instruction->Src;
      } else {
        if (Instruction->Op == Operation::Load &&
            Instruction->Semantics.MemoryWidth == kDoubleWordBitWidth &&
            Instruction->Src != Instruction->Dst &&
            !(Changed & registerBit(Instruction->Src))) {
          Cells[R] =
              memoryAddress(State.Registers[Instruction->Src].singleton(),
                            Instruction->Offset);
        }
        Registers &= ~registerBit(R);
      }
    }
    Changed |= registerBit(Instruction->Dst);
  }
  return Cells;
}

llvm::Error ContextFlow::refineLoadedEquality(const MedBlock &Block,
                                              size_t Successor,
                                              ContextState &State) {
  const auto *Branch = Index.find(Block.EndSlot - 1);
  if (!Branch || Branch->Width != kDoubleWordBitWidth ||
      (Branch->Op != Operation::Eq && Branch->Op != Operation::Ne) ||
      (Successor == *Branch->BranchTarget) != (Branch->Op == Operation::Eq))
    return llvm::Error::success();
  unsigned Register = Branch->Dst;
  RegisterValue Equal =
      Branch->Semantics.Source == OperandSourceKind::SourceRegister
          ? State.Registers[Branch->Src].singleton()
          : RegisterValue{RegisterValue::Kind::Constant,
                          normalizeImmediate(Branch->Immediate,
                                             Branch->Semantics.Immediate),
                          0};
  if (Equal.ValueKind != RegisterValue::Kind::Constant) {
    if (Branch->Semantics.Source != OperandSourceKind::SourceRegister)
      return llvm::Error::success();
    Equal = State.Registers[Branch->Dst].singleton();
    Register = Branch->Src;
  }
  if (Equal.ValueKind != RegisterValue::Kind::Constant ||
      !State.Registers[Register].unknown())
    return llvm::Error::success();
  auto Cells = unchangedLoadedCells(Block, registerBit(Register), State);
  if (!Cells)
    return Cells.takeError();
  if (const auto &Address = (*Cells)[Register]) {
    // This branch only observes the cell. The write-style update below
    // records its equality but conservatively invalidates possible aliases.
    // A prior pointer fact in a checked saved allocation still holds after
    // the observation, so retain that bounded fact without widening every
    // other memory path.
    const auto *Prefix =
        State.CompletedPrefix ? &*State.CompletedPrefix : nullptr;
    const bool PreserveSaved = Prefix && Prefix->HeapBelowArray &&
                               !Prefix->SavedAllocations.empty() &&
                               Equal.Value == 0;
    if (PreserveSaved) {
      const StoredRegisterMemory Before = State.Scratch.Values;
      State.Scratch.Values.writeValues(*Address, Equal);
      State.Scratch.Values.includeCells(
          Before,
          [&](const RegisterValue &Cell) {
            if (Cell == *Address ||
                !llvm::any_of(Prefix->SavedAllocations, [&](const auto &Saved) {
                  return Prefix->cellInSavedAllocation(Saved.Capture, Cell,
                                                       sizeof(uint64_t));
                }))
              return false;
            const auto Value = Before.readValues(Cell);
            return llvm::any_of(Value.values(), [](const RegisterValue &Part) {
              return Part.ValueKind == RegisterValue::Kind::SymbolicAddress;
            });
          },
          true);
    } else {
      State.Scratch.Values.writeValues(*Address, Equal);
    }
    State.Registers[Register] = Equal;
  }
  return llvm::Error::success();
}

void ContextFlow::transfer(const MedInstruction &Instruction,
                           ContextState &State, MissingRegisters *Missing,
                           bool PairwiseRanges) {
  transferTaggedMemory(Instruction, State);
  if (State.Nullable && Instruction.Op == Operation::Store) {
    for (const auto &Base : possibleValues(State.Registers[Instruction.Dst])) {
      const auto Address = memoryAddress(Base, Instruction.Offset);
      if (Address)
        State.Nullable->Values.invalidate(*Address,
                                          Instruction.Width / kBitsPerByte);
      else
        State.Nullable->Values.clear();
    }
    RegisterState Entry{};
    Entry[0] = State.Origins[Instruction.Dst].singleton();
    State.Nullable->Postconditions.store(
        substituteOrigin(
            {RegisterValue::Kind::StackAddress, 1, Instruction.Offset}, Entry,
            Program),
        Instruction.Width / kBitsPerByte, {}, &Program,
        CapturedAddresses.get());
  }
  if (State.Nullable && Instruction.Semantics.WritesDestination) {
    const bool Copy =
        Instruction.Op == Operation::Mov &&
        Instruction.Form == OperandForm::DstSrc &&
        Instruction.Width == kDoubleWordBitWidth &&
        (State.Nullable->Registers & registerBit(Instruction.Src));
    State.Nullable->Registers &= ~registerBit(Instruction.Dst);
    if (Copy)
      State.Nullable->Registers |= registerBit(Instruction.Dst);
    if (!State.Nullable->Registers)
      State.Nullable.reset();
  }
  const RegisterValue Base = State.Registers[Instruction.Src].singleton();
  const auto Address = Instruction.Op == Operation::Load
                           ? effectiveAddress(Base, Instruction.Offset)
                           : std::nullopt;
  const CallXMissingFact Source =
      Missing ? (*Missing)[Instruction.Src] : CallXMissingFact{};
  const CallXMissingFact Destination =
      Missing ? (*Missing)[Instruction.Dst] : CallXMissingFact{};
  transferValues(Instruction, State, PairwiseRanges);
  if (!Missing || !Instruction.Semantics.WritesDestination)
    return;
  CallXMissingFact &Why = (*Missing)[Instruction.Dst];
  Why = {};
  if (!State.Registers[Instruction.Dst].unknown())
    return;
  if (Instruction.Op == Operation::Load) {
    if (!Address && Source.Kind != CallXMissingFactKind::None) {
      Why = Source;
    } else {
      Why.Slot = Instruction.Slot;
      Why.Address = Address;
      Why.Coordinate = Base.ValueKind == RegisterValue::Kind::StackAddress
                           ? MemoryCoordinate::FrameRelative
                           : MemoryCoordinate::Absolute;
      Why.Kind =
          Why.Coordinate == MemoryCoordinate::FrameRelative ||
                  (Address && isScratchAddress(*Address))
              ? (Instruction.Semantics.MemoryWidth == kDoubleWordBitWidth
                     ? CallXMissingFactKind::ScratchWord
                     : CallXMissingFactKind::ScratchLoadWidth)
          : Base.ValueKind == RegisterValue::Kind::InstructionDataAddress ||
                  (Address && *Address >= kInputStart &&
                   *Address - kInputStart < kMemoryRegionSize)
              ? CallXMissingFactKind::RuntimeMemory
              : CallXMissingFactKind::UnmappedLoad;
    }
  } else if (Instruction.Op == Operation::Mov &&
             Instruction.Form == OperandForm::DstSrc &&
             Instruction.Width == kDoubleWordBitWidth &&
             Source.Kind != CallXMissingFactKind::None) {
    Why = Source;
  } else if ((Instruction.Op == Operation::Add ||
              Instruction.Op == Operation::Sub) &&
             Instruction.Form == OperandForm::DstImm &&
             Destination.Kind != CallXMissingFactKind::None) {
    Why = Destination;
  } else {
    Why.Kind = CallXMissingFactKind::RegisterWrite;
    Why.Slot = Instruction.Slot;
  }
}

CallXContextEvidence ContextFlow::evidence(const FunctionContext &Context,
                                           const MedInstruction &Instruction,
                                           const ContextState &State,
                                           const MissingRegisters &Missing,
                                           bool BeyondEntry) const {
  CallXContextEvidence Evidence;
  Evidence.SummaryID = Context.ID;
  Evidence.GeneralizedInputs = Context.Generic;
  Evidence.InputGeneralization = Context.Generic
                                     ? CallXInputGeneralization::UnknownEntry
                                     : CallXInputGeneralization::None;
  Evidence.CalleeEntrySlot = Program.Med.Blocks[Context.EntryBlock].StartSlot;
  Evidence.CallXSlot = Instruction.Slot;
  Evidence.BeyondEntryBlock = BeyondEntry;
  Evidence.InputExpression = State.InputExpressions[Instruction.CallRegister];
  classifyTarget(Evidence, State.Registers[Instruction.CallRegister],
                 Missing[Instruction.CallRegister]);
  return Evidence;
}

void ContextFlow::classifyTarget(CallXContextEvidence &Evidence,
                                 const ProvenValueSet &Values,
                                 const CallXMissingFact &Missing) const {
  Evidence.Result = CallXContextResult::UnknownTarget;
  Evidence.TargetAddress.reset();
  Evidence.TargetSlot.reset();
  Evidence.TargetValueAlternatives = {};
  Evidence.Missing = {};
  const RegisterValue Target = Values.singleton();
  if (Target.ValueKind == RegisterValue::Kind::Constant) {
    Evidence.TargetAddress = Target.Value;
    if (const auto Slot = rawTargetSlot(Target.Value)) {
      Evidence.Result = CallXContextResult::ProvenTarget;
      Evidence.TargetSlot = Slot;
      Evidence.TargetIsContinuation =
          Program.Low.Instructions[*Slot].IsContinuation;
    } else {
      Evidence.Result = CallXContextResult::InvalidTarget;
    }
  } else {
    Evidence.Missing = Missing;
    if (Values.values().size() > 1) {
      Evidence.TargetValueAlternatives = Values;
      const bool KnownRawTargets = std::all_of(
          Evidence.TargetValueAlternatives.values().begin(),
          Evidence.TargetValueAlternatives.values().end(),
          [&](const auto &Value) {
            return Value.ValueKind == RegisterValue::Kind::Constant &&
                   rawTargetSlot(Value.Value).has_value();
          });
      if (KnownRawTargets) {
        Evidence.Result = CallXContextResult::ProvenTargetSet;
        Evidence.Missing = {};
      } else {
        Evidence.Missing.Kind = CallXMissingFactKind::MultipleTargetValues;
      }
    } else if (Evidence.Missing.Kind == CallXMissingFactKind::None)
      Evidence.Missing.Kind = CallXMissingFactKind::SymbolicTarget;
  }
}

bool ContextFlow::inputExpressionBound(size_t Root,
                                       const ContextState &Input) const {
  const uint16_t Registers = InputExpressionRegisters[Root];
  for (unsigned R = 0; R < kRegisterCount; ++R)
    if ((Registers & registerBit(R)) && Input.Registers[R].unknown())
      return false;
  return true;
}

uint64_t ContextFlow::inputEvaluationBytes(size_t Root) const {
  return InputExpressions[Root].Depth *
         (sizeof(std::pair<size_t, bool>) + sizeof(CallXInputExpressionValue) +
          sizeof(ProvenValueSet) +
          3 * kCallXContextValueAlternatives * sizeof(RegisterValue));
}

llvm::Expected<ProvenValueSet> ContextFlow::evaluateInputExpression(
    size_t Root, const ContextState &Input, const ScratchState &EntryMemory,
    std::vector<CallXInputExpressionValue> &Proof) {
  const size_t Depth = InputExpressions[Root].Depth;
  std::vector<std::pair<size_t, bool>> Pending;
  Pending.reserve(Depth);
  Pending.emplace_back(Root, false);
  std::vector<ProvenValueSet> Results;
  Results.reserve(InputExpressionPaths[Root]);
  Proof.reserve(Depth);
  while (!Pending.empty()) {
    const auto [ID, Expanded] = Pending.back();
    Pending.pop_back();
    const auto &Node = InputExpressions[ID];
    if (!Expanded && (Node.Input || !Node.Alternatives.empty())) {
      Pending.emplace_back(ID, true);
      if (Node.Input)
        Pending.emplace_back(*Node.Input, false);
      else
        for (auto It = Node.Alternatives.rbegin();
             It != Node.Alternatives.rend(); ++It)
          Pending.emplace_back(*It, false);
      continue;
    }
    if (auto Error = visit())
      return Error;
    CallXInputExpressionValue Witness;
    Witness.Expression = ID;
    ProvenValueSet Values;
    if (Node.Kind == CallXInputExpressionKind::InputRegister) {
      Witness.Inputs = Input.Registers[Node.Register];
      std::optional<ProvenValueSet> Output;
      for (const auto &Value : possibleValues(Witness.Inputs)) {
        RegisterState Actual{};
        Actual[Node.Register] = Value;
        const ProvenValueSet Result(substituteOrigin(
            {RegisterValue::Kind::StackAddress, Node.Register + 1, Node.Offset},
            Actual, Program));
        if (!Output)
          Output = Result;
        else
          Output->join(Result);
      }
      Values = std::move(*Output);
    } else if (Node.Kind == CallXInputExpressionKind::Constant) {
      Values = Node.Constant;
    } else if (Node.Kind == CallXInputExpressionKind::InputAlternatives) {
      const size_t First = Results.size() - Node.Alternatives.size();
      Values = Results[First];
      for (size_t I = First + 1; I < Results.size(); ++I)
        Values.join(Results[I]);
      Results.resize(First);
      Witness.Inputs = Values;
    } else {
      Values = std::move(Results.back());
      Results.pop_back();
      Witness.Inputs = Values;
      const auto &Instruction = *Index.find(Node.InstructionSlot);
      if (Instruction.Op == Operation::Load) {
        if (Node.MemoryGuard && InputMemoryGuards[*Node.MemoryGuard].Unknown) {
          // The loaded bytes must come from the immutable program image.
          Values = loadTypedValue(Instruction, Values, {});
        } else if (Node.MemoryGuard) {
          const auto &Effects = InputMemoryGuards[*Node.MemoryGuard];
          const uint64_t Bytes = EntryMemory.Values.retainedByteEstimate();
          if (auto Error = retain(Bytes))
            return Error;
          const auto ReleaseMemory =
              llvm::scope_exit([&] { RetainedBytes -= Bytes; });
          for (size_t I = 0;
               I < EntryMemory.Values.size() + Effects.Writes.size() + 1; ++I)
            if (auto Error = visit())
              return Error;
          ScratchState Memory;
          Memory.Values = EntryMemory.Values;
          Effects.invalidate(Memory, Input.Registers, Program);
          Values = loadTypedValue(Instruction, Values, Memory.Values);
        } else {
          Values = loadTypedValue(Instruction, Values, EntryMemory.Values);
        }
      } else {
        std::optional<ProvenValueSet> Output;
        for (const auto &Value : possibleValues(Values)) {
          RegisterState Actual{};
          Actual[Instruction.Dst] = Value;
          applyRegisterTransfer(Instruction, Actual, Program.ExecutableImage);
          const ProvenValueSet Result(Actual[Instruction.Dst]);
          if (!Output)
            Output = Result;
          else
            Output->join(Result);
        }
        Values = std::move(*Output);
      }
    }
    Witness.Values = Values;
    Proof.push_back(std::move(Witness));
    if (Values.unknown())
      return Values;
    Results.push_back(std::move(Values));
  }
  return std::move(Results.back());
}

llvm::Expected<size_t> ContextFlow::applyStoredExpressions(
    const MemoryPostconditions &Postconditions, const ContextState &Input,
    const ScratchState &EntryMemory, ScratchState &Output) {
  size_t Applied = 0;
  llvm::Error Failure = llvm::Error::success();
  Postconditions.visitValues([&](const RegisterValue &Address,
                                 const ProvenValueSet &,
                                 std::optional<size_t> Expression) {
    if (Failure || !Expression || !inputExpressionBound(*Expression, Input))
      return;
    const auto Destination =
        substituteOrigins(Address, Input.Registers, Program).singleton();
    if (Destination.ValueKind == RegisterValue::Kind::Unknown)
      return;
    const uint64_t Bytes = inputEvaluationBytes(*Expression);
    if (auto Error = retain(Bytes)) {
      Failure = std::move(Error);
      return;
    }
    const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
    std::vector<CallXInputExpressionValue> Proof;
    auto Value =
        evaluateInputExpression(*Expression, Input, EntryMemory, Proof);
    if (!Value) {
      Failure = Value.takeError();
      return;
    }
    Applied += applyStoredWord(Output, Destination, *Value, Program);
  });
  if (Failure)
    return std::move(Failure);
  return Applied;
}

llvm::Error ContextFlow::composeStoredExpressions(
    const MemoryPostconditions &Fields, const ContextState &State,
    const std::array<ProvenValueSet, kRegisterCount> &OriginEntry,
    std::vector<std::pair<RegisterValue, size_t>> &Composed) {
  // The caller charges and retains this buffer until its rebound IDs have
  // entered the caller's postconditions. Both ordinary and tagged returns use
  // the same input substitution and pre-call memory-epoch guards.
  Composed.reserve(Fields.size());
  llvm::Error Failure = llvm::Error::success();
  Fields.visitValues([&](const RegisterValue &Address,
                         const ProvenValueSet &Origins,
                         std::optional<size_t> Expression) {
    if (Failure)
      return;
    if (!Expression) {
      if (!substituteOrigins(Origins, OriginEntry, Program).unknown())
        return;
      auto Root = inputOriginExpression(Origins);
      if (!Root) {
        Failure = Root.takeError();
        return;
      }
      Expression = *Root;
    }
    if (!Expression)
      return;
    auto Bound = composeReturnExpression(*Expression, State, OriginEntry);
    if (!Bound) {
      Failure = Bound.takeError();
      return;
    }
    if (*Bound)
      Composed.emplace_back(Address, **Bound);
  });
  return Failure;
}

llvm::Error ContextFlow::instantiateTargetInputs(FunctionContext &Caller,
                                                 const FunctionContext &Callee,
                                                 const ContextState &Input,
                                                 ContextCall &Edge) {
  if (Callee.Sites.empty())
    return llvm::Error::success();
  const auto &Templates =
      Callee.Generic ? Callee : *GenericContexts.at(Callee.EntryBlock);
  bool CheckedPath = false;
  std::optional<size_t> FirstCall;
  ProvenValueSet FirstCallTargets;
  uint64_t FirstCallTargetBytes = 0;
  const auto ReleaseFirstCallTargets =
      llvm::scope_exit([&] { RetainedBytes -= FirstCallTargetBytes; });
  const auto SelectFirstCall = [&]() -> llvm::Expected<std::optional<size_t>> {
    // Local caller facts cannot authorize a callee's conditional site unless
    // they select its path. Follow only known successors, stop at every call,
    // and never turn an unknown branch or a repeated block into reachability.
    uint64_t Bytes = stateBytes(Input);
    if (auto Error = retain(Bytes))
      return std::move(Error);
    const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
    ContextState Prefix = Input;
    std::set<size_t> Seen;
    uint64_t SeenBytes = 0;
    size_t BlockID = Callee.EntryBlock;
    while (!Seen.contains(BlockID)) {
      constexpr uint64_t NodeBytes = sizeof(size_t) + 4 * sizeof(void *);
      if (auto Error = retain(NodeBytes))
        return std::move(Error);
      SeenBytes += NodeBytes;
      Bytes += NodeBytes;
      Seen.insert(BlockID);
      const auto &Block = Program.Med.Blocks[BlockID];
      for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
        const auto *Instruction = Index.find(Slot);
        if (!Instruction)
          continue;
        if (auto Error = visit())
          return std::move(Error);
        if (Instruction->Call != CallKind::None) {
          if (Instruction->Call == CallKind::Indirect) {
            const auto &Targets = Prefix.Registers[Instruction->CallRegister];
            const uint64_t TargetBytes =
                sizeof(FirstCallTargets) + Targets.allocatedBytes();
            if (auto Error = retain(TargetBytes))
              return std::move(Error);
            FirstCallTargetBytes = TargetBytes;
            FirstCallTargets = Targets;
          }
          return std::optional<size_t>(Slot);
        }
        transferValues(*Instruction, Prefix);
        const uint64_t NewBytes = stateBytes(Prefix) + SeenBytes;
        if (NewBytes > Bytes) {
          if (auto Error = retain(NewBytes - Bytes))
            return std::move(Error);
        } else {
          RetainedBytes -= Bytes - NewBytes;
        }
        Bytes = NewBytes;
      }
      const auto *Last = Index.find(Block.EndSlot - 1);
      const auto Selected = knownBranchSuccessor(Last, Prefix);
      if (!Selected && Last &&
          Last->Semantics.Terminator == TerminatorKind::ConditionalJump)
        break;
      std::optional<size_t> Next;
      for (size_t E = Offsets[BlockID]; E < Offsets[BlockID + 1]; ++E) {
        if (Selected &&
            Program.Med.Blocks[Successors[E]].StartSlot != *Selected)
          continue;
        if (Next)
          return std::optional<size_t>{};
        Next = Successors[E];
      }
      if (!Next)
        break;
      BlockID = *Next;
    }
    return std::optional<size_t>{};
  };
  const auto AddSite = [&](CallXContextEvidence Site) -> llvm::Error {
    uint64_t Bytes = 2 * sizeof(Site) +
                     Site.TargetValueAlternatives.allocatedBytes() +
                     Site.InputExpressionValues.capacity() *
                         sizeof(CallXInputExpressionValue);
    for (const auto &Value : Site.InputExpressionValues)
      Bytes += Value.Inputs.allocatedBytes() + Value.Values.allocatedBytes();
    if (auto Error = retain(Bytes))
      return Error;
    Caller.RetainedBytes += Bytes;
    Edge.InputExpressionTargets.push_back(std::move(Site));
    return llvm::Error::success();
  };
  for (const auto &Template : Templates.Sites) {
    if (Template.TargetAddress ||
        Template.Result == CallXContextResult::ProvenTargetSet)
      continue;
    if (!Template.InputExpression) {
      // The caller can establish registers and spills locally even with
      // unknown entry inputs. Follow the selected path to its first call
      // when the generic callee lost the carrier at a join.
      if (!Callee.Generic ||
          (!Caller.Generic &&
           Edge.InputGeneralization !=
               CallXInputGeneralization::SpecializationLimit))
        continue;
      if (!CheckedPath) {
        auto Selected = SelectFirstCall();
        if (!Selected)
          return Selected.takeError();
        FirstCall = *Selected;
        CheckedPath = true;
      }
      if (FirstCall != Template.CallXSlot)
        continue;
      CallXContextEvidence Site = Template;
      classifyTarget(Site, FirstCallTargets, {});
      if (Site.Result != CallXContextResult::ProvenTarget &&
          Site.Result != CallXContextResult::ProvenTargetSet)
        continue;
      Site.CallerSeededFirstCall = true;
      if (auto Error = AddSite(std::move(Site)))
        return Error;
      continue;
    }
    const size_t Root = *Template.InputExpression;
    if (!inputExpressionBound(Root, Input))
      continue;
    if (Caller.Generic) {
      if (!CheckedPath) {
        auto Selected = SelectFirstCall();
        if (!Selected)
          return Selected.takeError();
        FirstCall = *Selected;
        CheckedPath = true;
      }
      if (FirstCall != Template.CallXSlot)
        continue;
    }
    const uint64_t TemporaryBytes = inputEvaluationBytes(Root);
    if (auto Error = retain(TemporaryBytes))
      return Error;
    const auto Release =
        llvm::scope_exit([&] { RetainedBytes -= TemporaryBytes; });
    std::vector<CallXInputExpressionValue> Proof;
    auto Evaluated = evaluateInputExpression(Root, Input, Input.Scratch, Proof);
    if (!Evaluated)
      return Evaluated.takeError();
    auto Values = std::move(*Evaluated);
    if (Values.unknown())
      continue;
    CallXContextEvidence Site = Template;
    classifyTarget(Site, Values, {});
    if (Site.Result == CallXContextResult::UnknownTarget)
      continue;
    if (!Callee.Generic) {
      // A concrete summary can establish the same target without publishing
      // its input-expression witness. Keep that independently evaluated
      // witness when it agrees; this changes no return or memory transfer.
      const auto Actual = llvm::find_if(Callee.Sites, [&](const auto &Known) {
        return Known.CallXSlot == Site.CallXSlot && Known.TargetAddress &&
               Known.TargetAddress == Site.TargetAddress;
      });
      if (Actual == Callee.Sites.end())
        continue;
      const auto Expression = Site.InputExpression;
      Site = *Actual;
      Site.InputExpression = Expression;
    }
    Site.InputExpressionValues = std::move(Proof);
    if (auto Error = AddSite(std::move(Site)))
      return Error;
    ++InstantiatedTargetInputExpressions;
  }
  return llvm::Error::success();
}

llvm::Expected<bool> ContextFlow::call(FunctionContext &Context,
                                       const MedInstruction &Instruction,
                                       ContextState &State, bool Collect) {
  State.Tagged.reset();
  State.Predicate.reset();
  const uint16_t PreservedNonzero =
      State.NonzeroRegisters &
      ~((uint16_t{1} << callClobberedRegisterCount(Instruction.Call)) - 1);
  State.NonzeroRegisters = PreservedNonzero;
  const auto RestoreScalarFacts = llvm::scope_exit([&] {
    State.Predicate.reset();
    State.NonzeroRegisters = PreservedNonzero;
  });
  if (Instruction.Call != CallKind::Indirect)
    return callTarget(Context, Instruction, State, Collect);
  const auto Targets = State.Registers[Instruction.CallRegister].values();
  if (Targets.size() < 2 ||
      !std::all_of(Targets.begin(), Targets.end(), [](const auto &Value) {
        return Value.ValueKind == RegisterValue::Kind::Constant;
      }))
    return callTarget(Context, Instruction, State, Collect);

  std::optional<ContextState> Joined;
  uint64_t JoinedBytes = 0;
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= JoinedBytes; });
  for (const auto &Target : Targets) {
    ContextState Alternative = State;
    Alternative.Registers[Instruction.CallRegister] = Target;
    const uint64_t AlternativeBytes = stateBytes(Alternative);
    if (auto Error = retain(AlternativeBytes))
      return std::move(Error);
    const auto ReleaseAlternative =
        llvm::scope_exit([&] { RetainedBytes -= AlternativeBytes; });
    // Apply each output and record its dependency before requesting another
    // specialization: an unreferenced callee cache node may be reclaimed.
    auto Continues = callTarget(Context, Instruction, Alternative, Collect);
    if (!Continues)
      return Continues.takeError();
    if (!*Continues)
      continue;
    if (Joined) {
      if (auto Error = joinStates(*Joined, Alternative))
        return std::move(Error);
    } else {
      Joined = std::move(Alternative);
    }
    const uint64_t Bytes = stateBytes(*Joined);
    if (Bytes > JoinedBytes) {
      if (auto Error = retain(Bytes - JoinedBytes))
        return std::move(Error);
    } else {
      RetainedBytes -= JoinedBytes - Bytes;
    }
    JoinedBytes = Bytes;
  }
  if (!Joined)
    return false;
  State = std::move(*Joined);
  return true;
}

std::optional<RegisterValue>
ContextFlow::immediatePostCallTag(const MedInstruction &Call,
                                  const ContextState &State, bool AllowWord,
                                  unsigned &TagWidth) const {
  // A tag loaded immediately after a call and compared before any memory
  // write is a caller-observed return discriminator. Keep the exact loaded
  // cell with the replay, so its payload can be selected by that guard.
  std::array<std::optional<RegisterValue>, kRegisterCount> TagLoads{};
  std::array<unsigned, kRegisterCount> LoadWidths{};
  const auto Output = memoryAddress(State.Registers[1].singleton());
  const size_t End =
      std::min(Call.Slot + Call.SlotWidth + 4, Program.Low.Instructions.size());
  for (size_t Slot = Call.Slot + Call.SlotWidth; Slot < End; ++Slot) {
    const auto *I = Index.find(Slot);
    if (!I)
      continue;
    if (I->Call != CallKind::None || I->Op == Operation::Store)
      break;
    if (I->Semantics.Terminator == TerminatorKind::ConditionalJump) {
      if ((I->Op == Operation::Eq || I->Op == Operation::Ne) &&
          I->Semantics.Source == OperandSourceKind::Immediate &&
          TagLoads[I->Dst]) {
        TagWidth = LoadWidths[I->Dst];
        return TagLoads[I->Dst];
      }
      break;
    }
    if (I->Semantics.Terminator != TerminatorKind::None)
      break;
    if (!I->Semantics.WritesDestination)
      continue;
    TagLoads[I->Dst].reset();
    LoadWidths[I->Dst] = 0;
    if (I->Op != Operation::Load || I->Src < kFirstCalleeSavedRegister)
      continue;
    const auto Address =
        memoryAddress(State.Registers[I->Src].singleton(), I->Offset);
    if (I->Semantics.MemoryWidth == kBitsPerByte) {
      TagLoads[I->Dst] = Address;
      LoadWidths[I->Dst] = 1;
    } else if (AllowWord &&
               (I->Semantics.MemoryWidth == kWordBitWidth ||
                I->Semantics.MemoryWidth == kDoubleWordBitWidth) &&
               Output && Address &&
               Output->ValueKind == RegisterValue::Kind::StackAddress &&
               Address->ValueKind == Output->ValueKind &&
               Address->Offset == Output->Offset &&
               Address->Value >= Output->Value &&
               Address->Value - Output->Value <=
                   kMaxModeledScratchBytes -
                       I->Semantics.MemoryWidth / kBitsPerByte) {
      TagLoads[I->Dst] = Address;
      LoadWidths[I->Dst] = I->Semantics.MemoryWidth / kBitsPerByte;
    }
  }
  return std::nullopt;
}

// For the complete matched helper, the short arm runs a forward word loop
// followed by a forward byte loop. Fold only the induction and effective
// address arithmetic of all but the last iteration. Each actual load and
// store still uses the ordinary transfer, in guest order even on overlap.
// The last iteration establishes the original exit registers and branch.
llvm::Expected<bool> ContextFlow::foldGuestCopyIterations(
    size_t EntrySlot, const MedBlock &Block, RegisterValue Length,
    ContextState &State, MemoryPathInstantiation &Result,
    llvm::function_ref<llvm::Error()> RetainState) {
  if (Length.ValueKind != RegisterValue::Kind::Constant ||
      Length.Value >= 128 ||
      (Program.Low.TheVersion != Version::V0 &&
       Program.Low.TheVersion != Version::V1))
    return false;
  const bool Words = Block.StartSlot == EntrySlot + 12;
  if (!Words && Block.StartSlot != EntrySlot + 22)
    return false;
  const unsigned Step = Words ? sizeof(uint64_t) : 1;
  const unsigned WordCount = Length.Value / sizeof(uint64_t);
  const unsigned First = Words ? 0 : WordCount * sizeof(uint64_t);
  const unsigned Count = Words ? WordCount : Length.Value - First;
  const auto Literal = [](uint64_t V) {
    return RegisterValue{RegisterValue::Kind::Constant, V, 0};
  };
  if (Count < 2 || State.Registers[1].singleton() != Literal(First) ||
      (Words && (State.Registers[4].singleton() != Literal(WordCount) ||
                 State.Registers[5].singleton() != Literal(0))) ||
      !boundedGuestMemcpy(EntrySlot))
    return false;
  const auto Dest = memoryAddress(State.Registers[6].singleton());
  const auto Source = memoryAddress(State.Registers[2].singleton());
  if (!Dest || !Source ||
      !State.Scratch.Values.canModelRange(*Dest, Length.Value) ||
      (!State.Scratch.Values.canModelRange(*Source, Length.Value) &&
       !(Source->ValueKind == RegisterValue::Kind::Constant &&
         Program.ExecutableImage.findRegion(Source->Value, Length.Value,
                                            true))))
    return false;

  auto Load = *Index.find(EntrySlot + (Words ? 16 : 26));
  auto Store = *Index.find(EntrySlot + (Words ? 17 : 27));
  Load.Src = 2;
  Store.Dst = 6;
  const unsigned FinalOffset = First + (Count - 1) * Step;
  for (unsigned Offset = First; Offset < FinalOffset; Offset += Step) {
    Load.Offset = Store.Offset = static_cast<int16_t>(Offset);
    if (auto Error = visit())
      return std::move(Error);
    addMemoryReadEffects(Result.Reads, Load, State);
    transferTaggedMemory(Load, State);
    transferValues(Load, State);
    if (auto Error = RetainState())
      return std::move(Error);
    if (auto Error = visit())
      return std::move(Error);
    addMemoryAccessEffects(Result.Effects, Store, State, Store.Dst);
    State.InputWrites.include(Result.Effects, symbolicInputs(), Program);
    State.InputSpills.clear();
    transferTaggedMemory(Store, State);
    transferValues(Store, State);
    if (auto Error = RetainState())
      return std::move(Error);
  }
  const auto SetCounter = [&](unsigned R, unsigned Value) -> llvm::Error {
    if (auto Error = visit())
      return Error;
    auto Move = *Index.find(EntrySlot + 10);
    Move.Dst = R;
    Move.Immediate = Value;
    transferTaggedMemory(Move, State);
    transferValues(Move, State);
    return RetainState();
  };
  if (auto Error = SetCounter(1, FinalOffset))
    return std::move(Error);
  if (Words)
    if (auto Error = SetCounter(5, Count - 1))
      return std::move(Error);
  Result.Stores += Count - 1;
  Result.Instructions += (Count - 1) * (Words ? 9 : 8);
  return true;
}

/// Replay a caller-selected memory path using the canonical load/store owner.
/// Fixed scalar-cell replay rejects returning syscalls and unproved cycles;
/// checked completed-array paths can traverse bounded cursor and count loops.
/// Transfer paths may complete counted copy loops. This creates no published
/// specialization.
/// Scalar branches join every reachable return; transfer paths still require
/// known successors. Opaque calls and unproven cycles establish no result.
llvm::Expected<std::optional<ContextFlow::MemoryPathInstantiation>>
ContextFlow::instantiateMemoryPath(const FunctionContext &Owner, size_t Entry,
                                   const ContextState &Input, bool FixedMemory,
                                   CaptureBinding Bind, size_t BindSlot,
                                   std::optional<RegisterValue> WatchedTag,
                                   unsigned WatchedTagWidth,
                                   bool PreserveOlderCallerCells) {
  const size_t EntrySlot = Program.Med.Blocks[Entry].StartSlot;
  if (ActiveEntries.contains(EntrySlot) ||
      ActiveEntries.size() >= Program.Config.MaxCallDepth - 1) {
    return std::optional<MemoryPathInstantiation>{};
  }
  if (!FixedMemory && !maximumCopyLength(Input.Registers[3])) {
    return std::optional<MemoryPathInstantiation>{};
  }
  llvm::FoldingSetNodeID ReplayKey;
  profileInput(ReplayKey, Entry, false, Input);
  ReplayKey.AddInteger(BindSlot);
  ReplayKey.AddBoolean(FixedMemory);
  ReplayKey.AddBoolean(PreserveOlderCallerCells);
  ReplayKey.AddBoolean(WatchedTag.has_value());
  if (WatchedTag) {
    ReplayKey.AddInteger(static_cast<unsigned>(WatchedTag->ValueKind));
    ReplayKey.AddInteger(WatchedTag->Value);
    ReplayKey.AddInteger(WatchedTag->Offset);
  }
  ReplayKey.AddInteger(WatchedTagWidth);
  const auto CacheKey = std::pair(Owner.ID, ReplayKey.ComputeHash());
  const auto [FirstCached, LastCached] =
      CompletedMemoryPaths.equal_range(CacheKey);
  for (auto It = FirstCached; It != LastCached; ++It) {
    const auto &Cached = It->second;
    if (Cached.Entry == Entry && Cached.BindSlot == BindSlot &&
        Cached.FixedMemory == FixedMemory && Cached.WatchedTag == WatchedTag &&
        Cached.PreserveOlderCallerCells == PreserveOlderCallerCells &&
        Cached.WatchedTagWidth == WatchedTagWidth && Cached.Input == Input) {
      return std::optional<MemoryPathInstantiation>(Cached.Result);
    }
  }
  const auto RememberPath = [&](const MemoryPathInstantiation &Path) {
    if (PreserveOlderCallerCells)
      return;
    const uint64_t Bytes =
        stateBytes(Input) + stateBytes(Path.Output) +
        sizeof(decltype(CompletedMemoryPaths)::value_type) +
        4 * sizeof(void *) +
        (Path.Effects.Writes.capacity() + Path.Reads.Writes.capacity()) *
            sizeof(MemoryWrite);
    if (Bytes > kCallXContextRetainedByteBudget - RetainedBytes)
      return;
    CompletedMemoryPaths.emplace(
        CacheKey,
        CachedMemoryPath{Entry, BindSlot, FixedMemory, PreserveOlderCallerCells,
                         WatchedTag, WatchedTagWidth, Input, Path, Bytes});
    RetainedBytes += Bytes;
    PeakRetainedBytes = std::max(PeakRetainedBytes, RetainedBytes);
  };
  const ProvenValueSet *Alternatives = nullptr;
  std::optional<unsigned> AlternativeRegister;
  std::optional<MemoryWrite> AlternativeCell;
  if (FixedMemory) {
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if ((InputRegisters[Entry] & registerBit(R)) &&
          Input.Registers[R].values().size() > 1) {
        Alternatives = &Input.Registers[R];
        AlternativeRegister = R;
        break;
      }
    if (!Alternatives)
      for (const auto &Read : GenericContexts.at(Entry)->ReadEffects.Writes) {
        const auto &Values = Input.Scratch.Values.readValues(
            Read.Address, static_cast<unsigned>(Read.Size));
        if (Values.values().size() > 1) {
          Alternatives = &Values;
          AlternativeCell = Read;
          break;
        }
      }
  } else if (Input.Registers[3].values().size() > 1) {
    Alternatives = &Input.Registers[3];
    AlternativeRegister = 3;
  }
  if (Alternatives) {
    std::optional<MemoryPathInstantiation> Joined;
    uint64_t JoinedBytes = 0;
    const auto InstantiationBytes = [](const MemoryPathInstantiation &Path) {
      return stateBytes(Path.Output) + sizeof(MemoryPathInstantiation) -
             sizeof(ContextState) +
             (Path.Effects.Writes.capacity() + Path.Reads.Writes.capacity()) *
                 sizeof(MemoryWrite);
    };
    const auto ReleaseJoined =
        llvm::scope_exit([&] { RetainedBytes -= JoinedBytes; });
    // Partition one complete input domain at a time. Fixed scalar paths must
    // prove every register/cell combination; transfer paths partition lengths
    // only. No correlation between independently joined inputs is guessed.
    for (const auto &Value : Alternatives->values()) {
      const uint64_t AlternativeBytes = stateBytes(Input);
      if (auto Error = retain(AlternativeBytes))
        return std::move(Error);
      const auto ReleaseAlternative =
          llvm::scope_exit([&] { RetainedBytes -= AlternativeBytes; });
      ContextState Alternative = Input;
      if (AlternativeRegister) {
        Alternative.Registers[*AlternativeRegister] = Value;
        Alternative.Origins[*AlternativeRegister] = Value;
      } else {
        Alternative.Scratch.Values.writeValues(
            AlternativeCell->Address, Value,
            static_cast<unsigned>(AlternativeCell->Size));
      }
      auto Path = instantiateMemoryPath(
          Owner, Entry, Alternative, FixedMemory, Bind, BindSlot, WatchedTag,
          WatchedTagWidth, PreserveOlderCallerCells);
      if (!Path)
        return Path.takeError();
      if (!*Path)
        return std::optional<MemoryPathInstantiation>{};
      // The completed child is still live while its result is joined. Charge
      // it until its storage is released or transferred to the joined result.
      uint64_t PathBytes = InstantiationBytes(**Path);
      if (auto Error = retain(PathBytes))
        return std::move(Error);
      const auto ReleasePath =
          llvm::scope_exit([&] { RetainedBytes -= PathBytes; });
      if (Joined) {
        // Publish an exact witness only when every input alternative executes
        // the same copy. The joined state and effects still cover alternatives
        // with different copies or no copy.
        if (Joined->CopySlot != (**Path).CopySlot ||
            Joined->CopySize != (**Path).CopySize) {
          Joined->CopySlot.reset();
          Joined->CopySize = 0;
        }
        Joined->MayCopy |= (**Path).MayCopy;
        if (auto Error = joinStates(Joined->Output, (**Path).Output))
          return std::move(Error);
        Joined->Effects.include((**Path).Effects, symbolicInputs(), Program);
        Joined->Reads.include((**Path).Reads, symbolicInputs(), Program);
        Joined->Instructions += (**Path).Instructions;
        Joined->Stores += (**Path).Stores;
      } else {
        Joined = std::move(**Path);
        JoinedBytes = PathBytes;
        PathBytes = 0;
      }
      const uint64_t Bytes = InstantiationBytes(*Joined);
      if (Bytes > JoinedBytes) {
        if (auto Error = retain(Bytes - JoinedBytes))
          return std::move(Error);
      } else {
        RetainedBytes -= JoinedBytes - Bytes;
      }
      JoinedBytes = Bytes;
    }
    if (Joined)
      RememberPath(*Joined);
    return Joined;
  }
  const auto HasRange = [](const ProvenValueSet &Values) {
    return llvm::any_of(Values.values(), [](const RegisterValue &Value) {
      return Value.ValueKind == RegisterValue::Kind::UnsignedRange ||
             Value.ValueKind == RegisterValue::Kind::SymbolicAddress;
    });
  };
  bool UnknownRead = false;
  // A completed-array proof must cover every reachable returning arm even
  // when a stack load used by a branch has no tracked scalar cell. A transfer
  // path can use the same join only if its local CFG is acyclic. A copy on
  // any path remains visible to later nested-call and syscall checks.
  bool MergeScalarBranches = FixedMemory && Input.CompletedPrefix.has_value();
  const bool MergeTransferBranches = [&] {
    if (FixedMemory || !Input.CompletedPrefix)
      return false;
    if (const auto Found = ForwardOnlyMemoryPaths.find(Entry);
        Found != ForwardOnlyMemoryPaths.end()) {
      return Found->second;
    }
    bool ForwardOnly = true;
    std::set<size_t> SeenBlocks;
    std::vector<size_t> PendingBlocks{Entry};
    while (!PendingBlocks.empty() && ForwardOnly) {
      const size_t Current = PendingBlocks.back();
      PendingBlocks.pop_back();
      if (!SeenBlocks.insert(Current).second)
        continue;
      for (size_t E = Offsets[Current]; E < Offsets[Current + 1]; ++E) {
        const size_t Next = Successors[E];
        if (BlockOrder[Next] <= BlockOrder[Current]) {
          ForwardOnly = false;
          break;
        }
        PendingBlocks.push_back(Next);
      }
    }
    ForwardOnlyMemoryPaths.emplace(Entry, ForwardOnly);
    return ForwardOnly;
  }();
  MergeScalarBranches |= MergeTransferBranches;
  std::optional<RegisterValue> ReplayTagAddress;
  unsigned ReplayTagWidth = 0;
  if (MergeTransferBranches ||
      (FixedMemory && Input.CompletedPrefix && MergeScalarBranches)) {
    const auto &Generic = *GenericContexts.at(Entry);
    if (Generic.TaggedReturn && Generic.TaggedReturn->Address.ValueKind !=
                                    RegisterValue::Kind::SymbolicAddress) {
      ReplayTagAddress =
          memoryAddress(substituteOrigins(Generic.TaggedReturn->Address,
                                          Input.Registers, Program)
                            .singleton());
      ReplayTagWidth = Generic.TaggedReturn->Width;
    }
  }
  if (WatchedTag && Input.CompletedPrefix && MergeScalarBranches) {
    ReplayTagAddress = WatchedTag;
    ReplayTagWidth = WatchedTagWidth;
  }
  if (FixedMemory) {
    for (unsigned R = 0; R < kRegisterCount; ++R)
      MergeScalarBranches |= (InputRegisters[Entry] & registerBit(R)) &&
                             HasRange(Input.Registers[R]);
    for (const auto &Read : GenericContexts.at(Entry)->ReadEffects.Writes) {
      const auto Values = Input.Scratch.Values.readValues(
          Read.Address, static_cast<unsigned>(Read.Size));
      UnknownRead |= Values.unknown();
      MergeScalarBranches |= Values.unknown() || HasRange(Values);
    }
  }
  // Literal inputs already select a complete scalar path. Preserve that
  // transfer without introducing CFG-join refinements or pending states;
  // bounded intervals need the forward-graph proof below.
  const auto Requested = Input.Registers[3].singleton();
  constexpr uint64_t ResultOverhead = sizeof(MemoryPathInstantiation) -
                                      sizeof(ContextState) + sizeof(size_t) +
                                      4 * sizeof(void *);
  uint64_t StateBytes = stateBytes(Input) + ResultOverhead;
  if (auto Error = retain(StateBytes))
    return std::move(Error);
  uint64_t SeenBytes = 0, PendingBytes = 0, ReturnBytes = 0;
  uint64_t ReplayTaggedBytes = 0;
  const auto Release = llvm::scope_exit([&] {
    RetainedBytes -=
        StateBytes + SeenBytes + PendingBytes + ReturnBytes + ReplayTaggedBytes;
  });
  ActiveEntries.insert(EntrySlot);
  const auto Leave = llvm::scope_exit([&] { ActiveEntries.erase(EntrySlot); });
  MemoryPathInstantiation Result;
  Result.Output = Input;
  auto &State = Result.Output;
  if (Options.AssumeZeroHeapWord && State.CompletedPrefix &&
      State.Scratch.Values.size() >=
          3 * kMaxModeledScratchBytes / (4 * sizeof(uint64_t))) {
    llvm::SmallVector<RegisterValue, 16> HeldPointers;
    for (unsigned R = 0; R < kFramePointerRegister; ++R)
      for (const auto &Value : Input.Registers[R].values())
        if (Value.ValueKind == RegisterValue::Kind::SymbolicAddress)
          HeldPointers.push_back(Value);
    llvm::SmallVector<RegisterValue, 16> NearbyCells;
    State.Scratch.Values.visitScalarCells(
        [&](const RegisterValue &Cell, unsigned, const ProvenValueSet &) {
          if (Cell.ValueKind != RegisterValue::Kind::SymbolicAddress)
            return;
          for (const auto &Pointer : HeldPointers) {
            int64_t Delta;
            if (Cell.Value == Pointer.Value &&
                !llvm::SubOverflow(Cell.Offset, Pointer.Offset, Delta) &&
                Delta >= -static_cast<int64_t>(sizeof(uint64_t)) &&
                Delta <= 4 * static_cast<int64_t>(sizeof(uint64_t))) {
              NearbyCells.push_back(Cell);
              break;
            }
          }
        });
    State.Scratch.Values.preferCells(NearbyCells);
  }
  if (State.CompletedPrefix && State.CompletedPrefix->HeapBelowArray) {
    // A completed nonempty array keeps the live cursor between the heap
    // header and the array. Re-establish that relational fact as a scalar
    // bound when a caller join retained the prefix but widened the word.
    constexpr UnsignedValueRange Bound{kHeapStart + sizeof(uint64_t),
                                       CheckedHeapTop - 48};
    auto &Memory = State.Scratch.Values;
    const auto &Old = Memory.readValues(kHeapStart);
    if (Old.unknown() || !llvm::all_of(Old.values(), [&](RegisterValue V) {
          const auto R = Memory.valueRange(V);
          return R && Bound.Lower <= R->Lower && R->Upper <= Bound.Upper;
        }))
      Memory.writeValues(kHeapStart, unsignedRangeValue(Bound));
  }
  State.Predicate.reset();
  State.NonzeroRegisters = 0;
  State.Tagged.reset();
  State.CertifiedArrayAllocation.reset();
  State.CheckedIndex.reset();
  // This matched replay uses the caller's current memory. Its canonical stores
  // update nonzero cells just like concrete cells, including across nested
  // calls.
  const auto RetainState = [&]() -> llvm::Error {
    const uint64_t NewBytes =
        stateBytes(State) + ResultOverhead +
        (Result.Effects.Writes.capacity() + Result.Reads.Writes.capacity()) *
            sizeof(MemoryWrite);
    if (NewBytes > StateBytes) {
      if (auto Error = retain(NewBytes - StateBytes))
        return Error;
    } else {
      RetainedBytes -= StateBytes - NewBytes;
    }
    StateBytes = NewBytes;
    return llvm::Error::success();
  };
  State.InputExpressions = {};
  if (FixedMemory) {
    State.Nullable.reset();
  }
  pushAbstractFrame(State, Program);
  pushAbstractFrame(State.Origins, Program);
  struct PathState {
    size_t Block;
    std::array<ProvenValueSet, kRegisterCount> Registers;

    bool operator<(const PathState &Other) const {
      if (Block != Other.Block)
        return Block < Other.Block;
      for (unsigned R = 0; R < kRegisterCount; ++R) {
        if (Registers[R] == Other.Registers[R])
          continue;
        return std::lexicographical_compare(
            Registers[R].values().begin(), Registers[R].values().end(),
            Other.Registers[R].values().begin(),
            Other.Registers[R].values().end(),
            [](const RegisterValue &L, const RegisterValue &R) {
              return std::tie(L.ValueKind, L.Value, L.Offset) <
                     std::tie(R.ValueKind, R.Value, R.Offset);
            });
      }
      return false;
    }
  };
  std::set<PathState> Seen;
  // An unknown fixed cell denotes every scalar value. Keep its acyclic
  // paths separate until return: joining a saved borrow flag before testing
  // it would discard the result bound proved on the corresponding edge.
  // This is uncached work charged to the existing visit and memory budgets.
  // A transfer witness belongs to one path until every returning path has
  // reached the join. Keeping it in the pending key also prevents a path
  // without the copy from merging into a path that executed it.
  using CountedPathCounters =
      std::array<uint16_t, kCallXContextValueAlternatives>;
  using PendingPathKey = std::pair<size_t, CountedPathCounters>;
  using PendingKey =
      std::tuple<size_t, size_t, PendingPathKey, std::optional<size_t>,
                 uint64_t, bool, bool, size_t, std::optional<uint64_t>>;
  std::map<PendingKey, ContextState> Pending;
  size_t NextPath = 0;
  size_t CapturedObjectPath = 0;
  std::optional<size_t> PathCopySlot;
  uint64_t PathCopySize = 0;
  bool PathMayCopy = false;
  bool PathHasStore = false;
  using CopyWitness = std::pair<std::optional<size_t>, uint64_t>;
  std::optional<CopyWitness> ReturnedCopy;
  bool UniformReturnedCopy = true;
  bool ReturnedMayCopy = false;
  constexpr uint64_t PendingOverhead = sizeof(decltype(Pending)::value_type) -
                                       sizeof(ContextState) +
                                       4 * sizeof(void *);
  std::optional<ContextState> Returned;
  std::optional<TaggedMemory> ReplayTagged;
  const auto AddInheritedTagCase = [&](TaggedMemoryCase Case) -> llvm::Error {
    if (!ReplayTagged)
      ReplayTagged = TaggedMemory{*ReplayTagAddress, ReplayTagWidth, 0, {}, {}};
    auto Existing = llvm::find_if(ReplayTagged->Cases, [&](const auto &Other) {
      return Other.Tags == Case.Tags;
    });
    if (Existing != ReplayTagged->Cases.end()) {
      joinDefinedObjectFields(Existing->Values, Existing->DefinedCaptures,
                              Case.Values, Case.DefinedCaptures);
      Existing->Postconditions.meet(Case.Postconditions);
      meetTaggedBorrowCells(*Existing, Case);
      for (uint64_t Capture : Case.DefinedCaptures) {
        auto &Captures = Existing->DefinedCaptures;
        const auto Position =
            std::lower_bound(Captures.begin(), Captures.end(), Capture);
        if (Position == Captures.end() || *Position != Capture)
          Captures.insert(Position, Capture);
      }
    } else if (ReplayTagged->Cases.size() < kCallXContextValueAlternatives) {
      ReplayTagged->Cases.push_back(std::move(Case));
    } else {
      ReplayTagAddress.reset();
      ReplayTagged.reset();
      RetainedBytes -= ReplayTaggedBytes;
      ReplayTaggedBytes = 0;
      return llvm::Error::success();
    }
    const uint64_t Bytes = ReplayTagged->retainedByteEstimate();
    if (Bytes > ReplayTaggedBytes) {
      if (auto Error = retain(Bytes - ReplayTaggedBytes))
        return Error;
    } else {
      RetainedBytes -= ReplayTaggedBytes - Bytes;
    }
    ReplayTaggedBytes = Bytes;
    return llvm::Error::success();
  };
  const auto CollectReplayTag = [&](const ContextState &Path) -> llvm::Error {
    if (!ReplayTagAddress)
      return llvm::Error::success();

    const auto Tags =
        Path.Scratch.Values.readValues(*ReplayTagAddress, ReplayTagWidth);
    // An exact tag at this exit selects the current scalar state. Stores made
    // after an inherited tagged call invalidate its saved payload cases, while
    // the scalar state already contains their final values on this path.
    if (Tags.singleton().ValueKind != RegisterValue::Kind::Constant &&
        Path.Tagged && Path.Tagged->Address == *ReplayTagAddress &&
        Path.Tagged->Width == ReplayTagWidth) {
      const auto MayShareTag = [&](const ProvenValueSet &Candidate) {
        if (Tags.unknown() || Candidate.unknown())
          return true;
        return llvm::any_of(Candidate.values(), [&](const RegisterValue &Left) {
          return llvm::any_of(Tags.values(), [&](const RegisterValue &Right) {
            const auto A = unsignedValueRange(Left);
            const auto B = unsignedValueRange(Right);
            return !A || !B || (A->Lower <= B->Upper && B->Lower <= A->Upper);
          });
        });
      };
      bool Inherited = false;
      for (const auto &Case : Path.Tagged->Cases) {
        if (!MayShareTag(Case.Tags))
          continue;
        if (auto Error = AddInheritedTagCase(Case))
          return Error;
        Inherited = true;
        if (!ReplayTagAddress)
          break;
      }
      if (Inherited)
        return llvm::Error::success();
    }
    if (Tags.unknown() || Tags.values().empty() ||
        llvm::any_of(Tags.values(), [](const RegisterValue &Value) {
          const auto Range = unsignedValueRange(Value);
          return !Range || Range->Lower > Range->Upper;
        })) {
      ReplayTagAddress.reset();
      ReplayTagged.reset();
      RetainedBytes -= ReplayTaggedBytes;
      ReplayTaggedBytes = 0;
      return llvm::Error::success();
    }
    if (!ReplayTagged)
      ReplayTagged = TaggedMemory{*ReplayTagAddress, ReplayTagWidth, 0, {}, {}};
    TaggedMemoryCase Case;
    Case.Tags = Tags;
    Case.Values = Path.Scratch.Values;
    collectTaggedBorrowCells(Case, Path.CompletedPrefix, Path.Scratch.Values,
                             Input.Registers[1].singleton(), Coordinates);
    Case.DefinedCaptures = Path.DefinedCaptures;
    auto Existing = llvm::find_if(ReplayTagged->Cases, [&](const auto &Other) {
      return Other.Tags == Case.Tags;
    });
    if (Existing != ReplayTagged->Cases.end()) {
      joinDefinedObjectFields(Existing->Values, Existing->DefinedCaptures,
                              Case.Values, Case.DefinedCaptures);
      meetTaggedBorrowCells(*Existing, Case);
      for (uint64_t Capture : Case.DefinedCaptures) {
        auto &Captures = Existing->DefinedCaptures;
        const auto Position =
            std::lower_bound(Captures.begin(), Captures.end(), Capture);
        if (Position == Captures.end() || *Position != Capture)
          Captures.insert(Position, Capture);
      }
    } else if (ReplayTagged->Cases.size() < kCallXContextValueAlternatives) {
      ReplayTagged->Cases.push_back(std::move(Case));
    } else {
      ReplayTagAddress.reset();
      ReplayTagged.reset();
      RetainedBytes -= ReplayTaggedBytes;
      ReplayTaggedBytes = 0;
      return llvm::Error::success();
    }
    const uint64_t Bytes = ReplayTagged->retainedByteEstimate();
    if (Bytes > ReplayTaggedBytes) {
      if (auto Error = retain(Bytes - ReplayTaggedBytes))
        return Error;
    } else {
      RetainedBytes -= ReplayTaggedBytes - Bytes;
    }
    ReplayTaggedBytes = Bytes;
    return llvm::Error::success();
  };
  struct BoundedProduct {
    size_t Slot;
    unsigned Register;
    uint64_t Step;
    UnsignedValueRange Count;
  };
  struct StridedEnd {
    uint64_t Capture;
    int64_t EndOffset;
    RegisterValue Base;
    uint64_t Step;
    uint64_t Maximum;
  };
  std::array<StridedEnd, kCallXContextValueAlternatives> StridedEnds{};
  size_t StridedEndCount = 0;
  struct CountedLoop {
    size_t HeaderSlot;
    size_t LatchSlot;
    unsigned CounterRegister;
  };
  std::array<CountedLoop, kCallXContextValueAlternatives> CountedLoops{};
  size_t CountedLoopCount = 0;
  const uint64_t ReplayStartVisits = Visits;
  constexpr uint64_t LoopReplayVisitBudget =
      kCallXContextInstructionVisitBudget / 64;
  bool ReplayedBackedge = false;
  size_t BlockID = Entry;
  while (true) {
    if (!MergeScalarBranches) {
      uint64_t NodeBytes = sizeof(PathState) + 4 * sizeof(void *);
      for (const auto &Value : State.Registers)
        NodeBytes += Value.allocatedBytes();
      if (auto Error = retain(NodeBytes))
        return std::move(Error);
      SeenBytes += NodeBytes;
      // Ignoring memory can reject a progressing memory-driven loop, but
      // cannot manufacture a returning path. Counted loops change registers.
      if (!Seen.insert(
                   {BlockID, FixedMemory
                                 ? std::array<ProvenValueSet, kRegisterCount>{}
                                 : State.Registers})
               .second)
        return std::optional<MemoryPathInstantiation>{};
    }
    const auto &Block = Program.Med.Blocks[BlockID];
    if (!FixedMemory) {
      auto Folded = foldGuestCopyIterations(EntrySlot, Block, Requested, State,
                                            Result, RetainState);
      if (!Folded)
        return Folded.takeError();
      PathHasStore |= *Folded;
    }
    const MedInstruction *Last = nullptr;
    bool ReturnedThisBlock = false;
    std::optional<BoundedProduct> Product;
    for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
      const auto *Instruction = Index.find(Slot);
      if (!Instruction)
        continue;
      // A loop replay remains an all-path proof. If its worklist does not
      // drain promptly, discard it without publishing a partial result.
      if (ReplayedBackedge &&
          Visits - ReplayStartVisits >= LoopReplayVisitBudget)
        return std::optional<MemoryPathInstantiation>{};
      if (auto Error = visit())
        return std::move(Error);
      // Every nested state keeps origins in the original caller's frame.
      // Recover a loaded frame pointer using the same owner as normal replay.
      refineOrigins(Owner, State);
      if (FixedMemory && State.CompletedPrefix && BlockID == Entry &&
          Instruction->Op == Operation::Store &&
          Instruction->Form == OperandForm::StoreReg &&
          Instruction->Width == kDoubleWordBitWidth &&
          Instruction->Dst == kFramePointerRegister &&
          Instruction->Src >= kFirstArgumentRegister &&
          Instruction->Src < kFirstArgumentRegister + kArgumentRegisterCount &&
          !State.Registers[Instruction->Src].unknown() &&
          llvm::all_of(
              State.Registers[Instruction->Src].values(),
              [](const RegisterValue &Value) {
                return Value.ValueKind == RegisterValue::Kind::StackAddress ||
                       Value.ValueKind == RegisterValue::Kind::SymbolicAddress;
              })) {
        const auto Cell =
            memoryAddress(State.Registers[kFramePointerRegister].singleton(),
                          Instruction->Offset);
        if (Cell && State.Scratch.Values.canModelRange(*Cell, sizeof(uint64_t)))
          // Preserve a proved caller pointer spilled in the entry prologue
          // across a later counted loop's finite scalar-cell eviction.
          State.Scratch.Values.preferCells({*Cell});
      }
      if (FixedMemory && State.CompletedPrefix && MergeScalarBranches &&
          Instruction->Op == Operation::Mul &&
          Instruction->Form == OperandForm::DstImm &&
          Instruction->Width == kDoubleWordBitWidth) {
        const uint64_t Step = normalizeImmediate(
            Instruction->Immediate, Instruction->Semantics.Immediate);
        const auto Count = State.Scratch.Values.valueRange(
            State.Registers[Instruction->Dst].singleton());
        // An exact count also needs the relational end when the base is a
        // bounded capture: its numeric interval alone cannot rank the loop.
        if (Step && Count && Count->Upper != 0 &&
            Count->Lower <= Count->Upper &&
            Count->Upper <= kMaxInstructionAccountCount &&
            Count->Upper <= UINT64_MAX / Step)
          Product = BoundedProduct{Slot, Instruction->Dst, Step, *Count};
        else
          Product.reset();
      }
      std::optional<std::pair<RegisterValue, BoundedProduct>> Sum;
      if (Product && Product->Slot + 2 == Slot &&
          Instruction->Op == Operation::Add &&
          Instruction->Form == OperandForm::DstSrc &&
          Instruction->Width == kDoubleWordBitWidth &&
          Instruction->Src == Product->Register) {
        const auto *Copy = Index.find(Slot - 1);
        if (Copy && Copy->Op == Operation::Mov &&
            Copy->Form == OperandForm::DstSrc &&
            Copy->Width == kDoubleWordBitWidth &&
            Copy->Dst == Instruction->Dst && Copy->Src != Product->Register) {
          const auto Base = State.Registers[Instruction->Dst].singleton();
          // Keep the exact signed base displacement. The value-range and
          // captured-difference proofs below both account for it.
          if (Base.ValueKind == RegisterValue::Kind::SymbolicAddress &&
              State.Registers[Copy->Src].singleton() == Base)
            Sum = std::pair{Base, *Product};
        }
      }
      ++Result.Instructions;
      Last = Instruction;
      if (Options.AssumeNeverReturningSyscalls &&
          Instruction->Call == CallKind::Syscall && Instruction->Syscall &&
          Instruction->Syscall->ReturnKind == SyscallReturnKind::Never) {
        if (!MergeScalarBranches)
          return std::optional<MemoryPathInstantiation>{};
        ReturnedThisBlock = true;
        break;
      }

      if (Instruction->Op == Operation::Exit) {

        // An empty path is useful for a zero-length nested copy, but still
        // needs an actual matched return; a zero argument alone proves nothing.
        if (!FixedMemory && !PathMayCopy && !PathHasStore &&
            Requested.Value != 0)
          return std::optional<MemoryPathInstantiation>{};
        for (unsigned R = kFirstCalleeSavedRegister; R < kRegisterCount; ++R) {
          State.Registers[R] = Input.Registers[R];
          State.Origins[R] = Input.Origins[R];
          State.InputExpressions[R] = Input.InputExpressions[R];
        }
        if (State.CompletedPrefix)
          State.CompletedPrefix->forgetRegisters(AllRegisters);
        State.CheckedIndex.reset();
        State.CertifiedArrayAllocation.reset();
        State.ValidatedAccountCountCarriers = 0;
        State.ValidatedArraySizeCarriers = 0;
        State.Predicate.reset();
        State.NonzeroRegisters = 0;
        if (ReplayTagAddress)
          if (auto Error = CollectReplayTag(State))
            return std::move(Error);
        if (auto Error = RetainState())
          return std::move(Error);
        if (MergeScalarBranches) {
          const CopyWitness Witness{PathCopySlot, PathCopySize};
          if (ReturnedCopy && *ReturnedCopy != Witness)
            UniformReturnedCopy = false;
          else if (!ReturnedCopy)
            ReturnedCopy = Witness;
          ReturnedMayCopy |= PathMayCopy;
          if (Returned) {
            if (auto Error = joinStates(*Returned, State))
              return std::move(Error);

          } else {
            if (auto Error = retain(stateBytes(State)))
              return std::move(Error);
            ReturnBytes = stateBytes(State);
            Returned = State;
          }
          const uint64_t Bytes = stateBytes(*Returned);
          if (Bytes > ReturnBytes) {
            if (auto Error = retain(Bytes - ReturnBytes))
              return std::move(Error);
          } else {
            RetainedBytes -= ReturnBytes - Bytes;
          }
          ReturnBytes = Bytes;
          ReturnedThisBlock = true;
          break;
        }
        Result.CopySlot = PathCopySlot;
        Result.CopySize = PathCopySize;
        Result.MayCopy = PathMayCopy;
        RememberPath(Result);
        return std::optional<MemoryPathInstantiation>(std::move(Result));
      }
      std::optional<size_t> ResolvedTarget = Instruction->CallTarget;
      if (Instruction->Call == CallKind::Indirect) {
        ResolvedTarget.reset();
        const auto Target =
            State.Registers[Instruction->CallRegister].singleton();
        if (Target.ValueKind == RegisterValue::Kind::Constant)
          ResolvedTarget = rawTargetSlot(Target.Value);
      }
      if (Instruction->Call == CallKind::Internal ||
          (Instruction->Call == CallKind::Indirect && ResolvedTarget)) {
        if (!ResolvedTarget || hasRegisteredLegacyRuntime(*Instruction))
          return std::optional<MemoryPathInstantiation>{};
        const auto ChildEntry = ByEntry.find(*ResolvedTarget);
        if (ChildEntry == ByEntry.end() || !Index.find(*ResolvedTarget))
          return std::optional<MemoryPathInstantiation>{};
        const auto Generic = GenericContexts.find(ChildEntry->second);
        if (Generic == GenericContexts.end() || !Generic->second->Complete) {
          return std::optional<MemoryPathInstantiation>{};
        }
        // This call cannot reach a guest return on any path. A scalar replay
        // may have other pending branches that do return, so discard only the
        // current path rather than rejecting the entire joined replay.
        if (!MayReturnFromBlock[ChildEntry->second]) {
          if (!MergeScalarBranches)
            return std::optional<MemoryPathInstantiation>{};
          ReturnedThisBlock = true;
          break;
        }
        const auto BindChild =
            [&](RegisterValue Value) -> llvm::Expected<RegisterValue> {
          auto Local =
              captureAddress(GenericContexts.at(Entry)->ID, Instruction->Slot,
                             Value.Value, (*CapturedAddresses)[Value.Value]);
          if (!Local)
            return Local.takeError();
          auto Bound = Bind(*Local);
          return Bound;
        };
        // An already bounded copy can be replayed by the transfer owner,
        // even when the outer path also joins scalar memory branches.
        const bool ChildFixedMemory = !Generic->second->HasMemoryTransfer ||
                                      !maximumCopyLength(State.Registers[3]);
        const bool MatchedBump = Options.AssumeZeroHeapWord &&
                                 checkedHeapBumpAllocator(*ResolvedTarget) &&
                                 State.CompletedPrefix &&
                                 State.CompletedPrefix->HeapBelowArray;
        const auto CountedRequest =
            [&]() -> std::optional<std::pair<unsigned, uint64_t>> {
          const size_t CallSlot = Instruction->Slot;
          if (!MatchedBump || CallSlot < 5 || BlockID == 0 ||
              BlockID == Entry || Block.StartSlot != CallSlot - 2 ||
              PredecessorCounts[BlockID] != 1)
            return std::nullopt;
          const auto &Predecessor = Program.Med.Blocks[BlockID - 1];
          if (Predecessor.EndSlot != Block.StartSlot ||
              Predecessor.StartSlot > CallSlot - 5 ||
              !llvm::is_contained(
                  llvm::ArrayRef<size_t>(Successors)
                      .slice(Offsets[BlockID - 1],
                             Offsets[BlockID] - Offsets[BlockID - 1]),
                  BlockID))
            return std::nullopt;
          const auto *CountCopy = Index.find(CallSlot - 5);
          const auto *Scale = Index.find(CallSlot - 4);
          const auto *ZeroGuard = Index.find(CallSlot - 3);
          const auto *RequestCopy = Index.find(CallSlot - 2);
          const auto *OtherArgument = Index.find(CallSlot - 1);
          if (!CountCopy || !Scale || !ZeroGuard || !RequestCopy ||
              !OtherArgument || CountCopy->Op != Operation::Mov ||
              CountCopy->Form != OperandForm::DstSrc ||
              CountCopy->Width != kDoubleWordBitWidth ||
              Scale->Op != Operation::Mul ||
              Scale->Form != OperandForm::DstImm ||
              Scale->Width != kDoubleWordBitWidth ||
              Scale->Dst != CountCopy->Dst || ZeroGuard->Op != Operation::Eq ||
              ZeroGuard->Width != kDoubleWordBitWidth ||
              ZeroGuard->Semantics.Source != OperandSourceKind::Immediate ||
              ZeroGuard->Dst != CountCopy->Dst ||
              normalizeImmediate(ZeroGuard->Immediate,
                                 ZeroGuard->Semantics.Immediate) != 0 ||
              !ZeroGuard->BranchTarget ||
              *ZeroGuard->BranchTarget == Block.StartSlot ||
              RequestCopy->Op != Operation::Mov ||
              RequestCopy->Form != OperandForm::DstSrc ||
              RequestCopy->Width != kDoubleWordBitWidth ||
              RequestCopy->Dst != 1 || RequestCopy->Src != CountCopy->Dst ||
              OtherArgument->Op != Operation::Mov ||
              OtherArgument->Width != kDoubleWordBitWidth ||
              (OtherArgument->Form != OperandForm::DstSrc &&
               OtherArgument->Form != OperandForm::DstImm) ||
              OtherArgument->Dst != 2)
            return std::nullopt;
          const unsigned Carrier = CountCopy->Dst;
          const unsigned CountRegister = CountCopy->Src;
          if (Carrier < kFirstCalleeSavedRegister ||
              Carrier >= kFramePointerRegister ||
              CountRegister < kFirstCalleeSavedRegister ||
              CountRegister >= kFramePointerRegister ||
              CountRegister == Carrier ||
              State.Registers[1] != State.Registers[Carrier])
            return std::nullopt;
          const uint64_t Stride =
              normalizeImmediate(Scale->Immediate, Scale->Semantics.Immediate);
          const auto Count = State.Scratch.Values.valueRange(
              State.Registers[CountRegister].singleton());
          if (!Stride || !Count || Count->Lower == 0 ||
              Count->Upper > kMaxInstructionAccountCount ||
              Count->Upper > CheckedHeapBytes / Stride)
            return std::nullopt;
          return std::pair{Carrier, Stride};
        }();
        if (MatchedBump)
          State.CompletedPrefix->rememberMarkedRecordCells();
        std::optional<uint64_t> MinimumRequest;
        if (MatchedBump && !State.Registers[1].unknown()) {
          for (const auto &Request : State.Registers[1].values()) {
            const auto Range = State.Scratch.Values.valueRange(Request);
            if (!Range || Range->Lower == 0) {
              MinimumRequest.reset();
              break;
            }
            MinimumRequest =
                std::min(MinimumRequest.value_or(Range->Lower), Range->Lower);
          }
        }
        unsigned ChildWatchWidth = 1;
        const bool CertifiedRecordResult =
            State.CompletedPrefix && State.CompletedPrefix->Iterator &&
            State.CompletedPrefix->Iterator->CurrentRecordRegisters;
        const bool CheckedHeapArray =
            State.CompletedPrefix && State.CompletedPrefix->HeapBelowArray &&
            State.CompletedPrefix->NonemptyOriginalCount &&
            State.CompletedPrefix->Cells
                    .readValues(State.CompletedPrefix->ArraySource)
                    .singleton() ==
                RegisterValue{RegisterValue::Kind::Constant, 1, 0} &&
            State.CompletedPrefix->Cells
                    .readValues(State.CompletedPrefix->countCell())
                    .singleton() ==
                RegisterValue{RegisterValue::Kind::Constant, 2, 0};
        auto ChildWatch = immediatePostCallTag(
            *Instruction, State, CertifiedRecordResult || CheckedHeapArray,
            ChildWatchWidth);
        if (!ChildWatch && WatchedTag) {
          const auto First = memoryAddress(State.Registers[1].singleton(), 0);
          const auto Watch = memoryAddress(*WatchedTag, 0);
          const bool SameObject =
              First && Watch && First->ValueKind == Watch->ValueKind &&
              ((First->ValueKind == RegisterValue::Kind::SymbolicAddress &&
                First->Value == Watch->Value &&
                static_cast<uint64_t>(Watch->Offset) -
                        static_cast<uint64_t>(First->Offset) <=
                    kMaxModeledScratchBytes) ||
               (First->ValueKind != RegisterValue::Kind::SymbolicAddress &&
                First->Offset == 0 && Watch->Offset == 0 &&
                Watch->Value - First->Value <= kMaxModeledScratchBytes));
          if (SameObject) {
            ChildWatch = WatchedTag;
            ChildWatchWidth = WatchedTagWidth;
          }
        }
        const auto EarlierPointerAllocations =
            MatchedBump && State.CompletedPrefix
                ? State.CompletedPrefix->pointerBearingAllocations(
                      State.Scratch.Values)
                : std::vector<std::pair<uint64_t, int64_t>>{};
        const auto HeapCursorBeforeChild =
            State.Scratch.Values.readValues(kHeapStart).singleton();
        auto Child = instantiateMemoryPath(
            Owner, ChildEntry->second, State, ChildFixedMemory, BindChild,
            Instruction->Slot, ChildWatch, ChildWatchWidth,
            PreserveOlderCallerCells);

        const auto CheckedAllocatedCopy = [&] {
          const size_t CallSlot = Instruction->Slot;
          if (!Options.AssumeZeroHeapWord || !State.CompletedPrefix ||
              !State.CompletedPrefix->HeapBelowArray || CallSlot < 23 ||
              !boundedGuestMemcpy(*ResolvedTarget) ||
              Block.StartSlot != CallSlot - 2)
            return false;
          const auto *RequestCopy = Index.find(CallSlot - 12);
          const auto *OtherArgument = Index.find(CallSlot - 11);
          const auto *Bump = Index.find(CallSlot - 10);
          const auto *ResultCopy = Index.find(CallSlot - 9);
          const auto *SourceLoad = Index.find(CallSlot - 8);
          const auto *Guard = Index.find(CallSlot - 7);
          const auto *ZeroGuard = Index.find(CallSlot - 19);
          const auto *DestinationCopy = Index.find(CallSlot - 2);
          const auto *LengthCopy = Index.find(CallSlot - 1);
          if (!RequestCopy || !OtherArgument || !Bump || !ResultCopy ||
              !SourceLoad || !Guard || !ZeroGuard || !DestinationCopy ||
              !LengthCopy || RequestCopy->Op != Operation::Mov ||
              RequestCopy->Form != OperandForm::DstSrc ||
              RequestCopy->Width != kDoubleWordBitWidth ||
              RequestCopy->Dst != 1 ||
              RequestCopy->Src < kFirstCalleeSavedRegister ||
              RequestCopy->Src >= kFramePointerRegister ||
              OtherArgument->Op != Operation::Mov || OtherArgument->Dst != 2 ||
              OtherArgument->Width != kDoubleWordBitWidth ||
              Bump->Call != CallKind::Internal || !Bump->CallTarget ||
              !checkedHeapBumpAllocator(*Bump->CallTarget) ||
              ResultCopy->Op != Operation::Mov ||
              ResultCopy->Form != OperandForm::DstSrc ||
              ResultCopy->Width != kDoubleWordBitWidth ||
              ResultCopy->Src != 0 ||
              ResultCopy->Dst < kFirstCalleeSavedRegister ||
              ResultCopy->Dst >= kFramePointerRegister ||
              ResultCopy->Dst == RequestCopy->Src ||
              SourceLoad->Op != Operation::Load ||
              SourceLoad->Width != kDoubleWordBitWidth ||
              SourceLoad->Dst != 2 || Guard->Op != Operation::Ne ||
              Guard->Width != kDoubleWordBitWidth ||
              Guard->Semantics.Source != OperandSourceKind::Immediate ||
              Guard->Dst != ResultCopy->Dst || !Guard->BranchTarget ||
              *Guard->BranchTarget != CallSlot - 2 ||
              normalizeImmediate(Guard->Immediate,
                                 Guard->Semantics.Immediate) != 0 ||
              ZeroGuard->Op != Operation::Eq ||
              ZeroGuard->Width != kDoubleWordBitWidth ||
              ZeroGuard->Semantics.Source != OperandSourceKind::Immediate ||
              ZeroGuard->Dst != RequestCopy->Src || !ZeroGuard->BranchTarget ||
              *ZeroGuard->BranchTarget != CallSlot - 2 ||
              normalizeImmediate(ZeroGuard->Immediate,
                                 ZeroGuard->Semantics.Immediate) != 0 ||
              DestinationCopy->Op != Operation::Mov ||
              DestinationCopy->Form != OperandForm::DstSrc ||
              DestinationCopy->Width != kDoubleWordBitWidth ||
              DestinationCopy->Dst != 1 ||
              DestinationCopy->Src != ResultCopy->Dst ||
              LengthCopy->Op != Operation::Mov ||
              LengthCopy->Form != OperandForm::DstSrc ||
              LengthCopy->Width != kDoubleWordBitWidth ||
              LengthCopy->Dst != 3 || LengthCopy->Src != RequestCopy->Src)
            return false;
          const auto ReturningPredecessors = [&](size_t NextBlock) {
            llvm::SmallVector<size_t, 2> Incoming;
            for (size_t Earlier = 0; Earlier < Program.Med.Blocks.size();
                 ++Earlier)
              for (size_t E = Offsets[Earlier]; E < Offsets[Earlier + 1]; ++E)
                if (Successors[E] == NextBlock && MayReturnFromBlock[Earlier] &&
                    !llvm::is_contained(Incoming, Earlier))
                  Incoming.push_back(Earlier);
            return Incoming;
          };
          const auto Incoming = ReturningPredecessors(BlockID);
          if (Incoming.size() != 2)
            return false;
          std::optional<size_t> GuardBlock, ZeroBlock;
          for (size_t Previous : Incoming) {
            const auto &Predecessor = Program.Med.Blocks[Previous];
            if (Predecessor.StartSlot == CallSlot - 9 &&
                Predecessor.EndSlot == CallSlot - 6)
              GuardBlock = Previous;
            else if (Predecessor.StartSlot <= CallSlot - 19 &&
                     Predecessor.EndSlot == CallSlot - 18)
              ZeroBlock = Previous;
          }
          if (!GuardBlock || !ZeroBlock)
            return false;
          const auto BumpIncoming = ReturningPredecessors(*GuardBlock);
          return BumpIncoming.size() == 1 &&
                 Program.Med.Blocks[BumpIncoming.front()].StartSlot <=
                     CallSlot - 12 &&
                 Program.Med.Blocks[BumpIncoming.front()].EndSlot ==
                     CallSlot - 9;
        }();

        if (Child && !*Child && CheckedAllocatedCopy) {
          // The zero-length arm writes nothing. On the other returning arm,
          // the checked bump's nonzero result B has B+R<=the preceding heap
          // cursor, which the current prefix puts below the array. The exact
          // helper writes only R bytes from B. Model its ordinary
          // may-write as the whole heap below the top, while retaining the
          // array's separate relational certificate on this replay path.
          MemoryPathInstantiation Copy;
          Copy.Output = State;
          Copy.Effects.addWrite(
              {RegisterValue::Kind::Constant, kHeapStart + sizeof(uint64_t), 0},
              CheckedHeapBytes - sizeof(uint64_t), Program);
          Copy.Reads = Generic->second->ReadEffects;
          Copy.Stores = 1;
          Copy.Effects.invalidate(Copy.Output.Scratch, State.Registers,
                                  Program);
          Copy.Effects.invalidate(Copy.Output.OriginScratch, State.Registers,
                                  Program);
          const RegisterValue HeapPayload{RegisterValue::Kind::Constant,
                                          kHeapStart + sizeof(uint64_t), 0};
          Copy.Output.InputSpills.invalidate(HeapPayload, CheckedHeapBytes -
                                                              sizeof(uint64_t));
          Copy.Output.NonzeroSpills.invalidate(
              HeapPayload, CheckedHeapBytes - sizeof(uint64_t));
          Copy.Output.ValidatedAccountCountSpills.invalidate(
              HeapPayload, CheckedHeapBytes - sizeof(uint64_t));
          Copy.Output.Postconditions.invalidate(Copy.Effects, symbolicInputs(),
                                                Program);
          Copy.Output.InputWrites.include(Copy.Effects, symbolicInputs(),
                                          Program);
          const unsigned Clobbered =
              callClobberedRegisterCount(Instruction->Call);
          const uint16_t Mask = (uint16_t{1} << Clobbered) - 1;
          for (unsigned R = 0; R < Clobbered; ++R) {
            Copy.Output.Registers[R] = {};
            Copy.Output.Origins[R] = {};
            Copy.Output.InputExpressions[R] = {};
          }
          Copy.Output.CompletedPrefix->forgetRegisters(Mask);
          Copy.Output.Tagged.reset();
          Copy.Output.Nullable.reset();
          Copy.Output.Predicate.reset();
          Copy.Output.NonzeroRegisters &= ~Mask;
          Copy.Output.ValidatedAccountCountCarriers &= ~Mask;
          Copy.Output.ValidatedArraySizeCarriers = 0;
          Copy.Output.CertifiedArrayAllocation.reset();
          *Child = std::move(Copy);
        }

        if (Child && !*Child && Generic->second->WritesOnlyOwnAndChildFrames &&
            !Generic->second->MayHaveUnwindowedInputWrite) {
          // A complete child with no externally visible writes may have
          // control flow that the scalar replayer cannot follow. Its local
          // frame stores cannot touch this caller's checked array or stack
          // cells. Keep those cells and forget every call-clobbered value.
          MemoryPathInstantiation FrameOnly;
          FrameOnly.Output = State;
          FrameOnly.Effects = Generic->second->Effects;
          FrameOnly.Reads = Generic->second->ReadEffects;
          const unsigned Clobbered =
              callClobberedRegisterCount(Instruction->Call);
          const uint16_t Mask = (uint16_t{1} << Clobbered) - 1;
          for (unsigned R = 0; R < Clobbered; ++R) {
            FrameOnly.Output.Registers[R] = {};
            FrameOnly.Output.Origins[R] = {};
            FrameOnly.Output.InputExpressions[R] = {};
          }
          if (FrameOnly.Output.CompletedPrefix)
            FrameOnly.Output.CompletedPrefix->forgetRegisters(Mask);
          FrameOnly.Output.Tagged.reset();
          FrameOnly.Output.Nullable.reset();
          FrameOnly.Output.Predicate.reset();
          FrameOnly.Output.NonzeroRegisters &= ~Mask;
          FrameOnly.Output.ValidatedAccountCountCarriers &= ~Mask;
          FrameOnly.Output.ValidatedArraySizeCarriers = 0;
          FrameOnly.Output.CertifiedArrayAllocation.reset();
          *Child = std::move(FrameOnly);
        }
        if (!Child)
          return Child.takeError();
        if (!*Child)
          return std::optional<MemoryPathInstantiation>{};
        if (State.CompletedPrefix && !(**Child).Effects.Unknown) {
          std::vector<RegisterValue> CallerHeld;
          for (unsigned R = kFirstCalleeSavedRegister;
               R < kFramePointerRegister; ++R)
            for (const auto &Value : Input.Registers[R].values())
              if (Value.ValueKind == RegisterValue::Kind::SymbolicAddress)
                CallerHeld.push_back(Value);
          const auto NearCallerHeld = [&](const RegisterValue &Cell) {
            if (Cell.ValueKind != RegisterValue::Kind::SymbolicAddress)
              return false;
            for (const auto &Pointer : CallerHeld) {
              int64_t Delta;
              if (Cell.Value == Pointer.Value &&
                  !llvm::SubOverflow(Cell.Offset, Pointer.Offset, Delta) &&
                  Delta >= -static_cast<int64_t>(sizeof(uint64_t)) &&
                  Delta <= 4 * static_cast<int64_t>(sizeof(uint64_t)))
                return true;
            }
            return false;
          };
          const auto FrameTop =
              memoryAddress(State.Registers[kFramePointerRegister].singleton());
          const uint64_t FrameStride =
              automaticFrameStride(Program.Low.TheVersion, Program.Config);
          const auto SavedOuterFramePointer = [&](const RegisterValue &Cell) {
            return FrameTop &&
                   savedOuterFramePointerCell(State.Scratch.Values, *FrameTop,
                                              FrameStride, Cell);
          };
          const auto OlderCallerHeldStackCell = [&](const RegisterValue &Cell) {
            if (!PreserveOlderCallerCells || !FrameTop ||
                FrameTop->ValueKind != RegisterValue::Kind::StackAddress ||
                Cell.ValueKind != RegisterValue::Kind::StackAddress ||
                FrameTop->Value < FrameStride ||
                Cell.Value > FrameTop->Value - FrameStride)
              return false;
            for (unsigned R = kFirstCalleeSavedRegister;
                 R < kFramePointerRegister; ++R)
              for (const auto &RawPointer : State.Registers[R].values()) {
                const auto Pointer = memoryAddress(RawPointer);
                if (Pointer &&
                    Pointer->ValueKind == RegisterValue::Kind::StackAddress &&
                    Pointer->Value <= Cell.Value &&
                    Cell.Value - Pointer->Value < Program.Config.StackFrameSize)
                  return true;
              }
            return false;
          };
          const auto RestoreInputCell = [&](const RegisterValue &Cell) {
            return NearCallerHeld(Cell) || SavedOuterFramePointer(Cell) ||
                   OlderCallerHeldStackCell(Cell);
          };
          bool Missing = false;
          if (!CallerHeld.empty() || FrameTop)
            State.Scratch.Values.visitScalarCells([&](const RegisterValue &Cell,
                                                      unsigned Width,
                                                      const ProvenValueSet &) {
              Missing |= RestoreInputCell(Cell) &&
                         (**Child)
                             .Output.Scratch.Values.readValues(Cell, Width)
                             .unknown();
            });
          if (Missing) {
            ScratchState Surviving = State.Scratch;
            // Frame writes in the child effect start at the child's r10.
            auto ChildEntryRegisters = State.Registers;
            pushAbstractFrame(ChildEntryRegisters, Program);
            (**Child).Effects.invalidate(Surviving, ChildEntryRegisters,
                                         Program);
            // A complete replay can evict a saved caller pointer from its
            // finite scalar table. Reimport it only if the replay's writes
            // prove the original stack word unchanged.
            (**Child).Output.Scratch.Values.includeCells(
                Surviving.Values, RestoreInputCell, true);
          }
        }
        if (MatchedBump && (**Child).Output.CompletedPrefix &&
            (**Child).Output.CompletedPrefix->ArraySource ==
                State.CompletedPrefix->ArraySource) {
          auto &Prefix = *(**Child).Output.CompletedPrefix;
          if (Prefix.Cells.readValues(Prefix.ArraySource).singleton() ==
                  RegisterValue{RegisterValue::Kind::Constant, 1, 0} &&
              Prefix.Cells.readValues(Prefix.countCell()).singleton() ==
                  RegisterValue{RegisterValue::Kind::Constant, 2, 0}) {
            // The matched allocator either leaves H unchanged or returns its
            // new cursor B=align_down(H-R). In the latter case B+R<=H<=A.
            Prefix.HeapBelowArray = true;
            Prefix.HeapFence = State.CompletedPrefix->HeapFence;
            Prefix.saveAllocation();
            Prefix.inheritAllocations(*State.CompletedPrefix);
            if (MinimumRequest && !(**Child).Output.Registers[0].unknown()) {
              // A first bump from a zero heap word can return an exact
              // literal, while another returning arm has a captured result.
              // Name the literal at this call site before the caller advances
              // it. An exact numeric match alone would not prove that a later
              // pointer still came from this allocation.
              auto &Returned = (**Child).Output.Registers[0];
              std::optional<ProvenValueSet> NamedReturns;
              std::vector<std::pair<uint64_t, RegisterValue>> NamedLiterals;
              for (auto Value : Returned.values()) {
                if (Value.ValueKind == RegisterValue::Kind::Constant &&
                    Value.Value != 0 && Value.Offset == 0 &&
                    Value.Value >= kHeapStart + sizeof(uint64_t) &&
                    Value.Value <= CheckedHeapTop &&
                    *MinimumRequest <= CheckedHeapTop - Value.Value) {
                  auto Capture =
                      captureAddress(Owner.ID, Instruction->Slot, Value.Value,
                                     {Value.Value, Value.Value});
                  if (!Capture)
                    return Capture.takeError();
                  NamedLiterals.emplace_back(Value.Value, *Capture);
                  Value = *Capture;
                }
                if (!NamedReturns)
                  NamedReturns = Value;
                else
                  NamedReturns->join(Value);
              }
              if (!NamedLiterals.empty() && NamedReturns) {
                Returned = std::move(*NamedReturns);
                // The old nullable case was attached to one of the former
                // alternatives. It cannot describe both named returns.
                if ((**Child).Output.Nullable &&
                    ((**Child).Output.Nullable->Registers & registerBit(0)))
                  (**Child).Output.Nullable.reset();
                if ((**Child).Output.Tagged &&
                    ((**Child).Output.Tagged->Registers & registerBit(0)))
                  (**Child).Output.Tagged.reset();
                auto &Origins = (**Child).Output.Origins[0];
                if (!Origins.unknown()) {
                  std::optional<ProvenValueSet> NamedOrigins;
                  for (auto Value : Origins.values()) {
                    if (Value.ValueKind == RegisterValue::Kind::Constant &&
                        Value.Offset == 0)
                      for (const auto &[Literal, Capture] : NamedLiterals)
                        if (Value.Value == Literal) {
                          Value = Capture;
                          break;
                        }
                    if (!NamedOrigins)
                      NamedOrigins = Value;
                    else
                      NamedOrigins->join(Value);
                  }
                  if (NamedOrigins)
                    Origins = std::move(*NamedOrigins);
                }
              }
              relateBumpToEarlierCursor(
                  (**Child).Output.Scratch.Values, HeapCursorBeforeChild,
                  (**Child).Output.Registers[0], *MinimumRequest);
              relateBumpToHeapFence(
                  (**Child).Output.Scratch.Values, *State.CompletedPrefix,
                  (**Child).Output.Registers[0], *MinimumRequest);
              std::vector<uint64_t> Captures;
              std::optional<int64_t> BaseOffset;
              bool MixedOffsets = false;
              for (const auto &Value : (**Child).Output.Registers[0].values()) {
                if (Value.ValueKind == RegisterValue::Kind::Constant &&
                    Value.Value == 0)
                  continue;
                const auto Range =
                    (**Child).Output.Scratch.Values.valueRange(Value);
                if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress ||
                    !Range || Range->Lower == 0)
                  continue;
                if (BaseOffset && *BaseOffset != Value.Offset) {
                  MixedOffsets = true;
                  break;
                }
                BaseOffset = Value.Offset;
                Captures.push_back(Value.Value);
              }
              llvm::sort(Captures);
              Captures.erase(std::unique(Captures.begin(), Captures.end()),
                             Captures.end());
              if (!MixedOffsets && !Captures.empty()) {
                Prefix.Allocation = CompletedArrayPrefix::AllocationBelowArray{
                    std::move(Captures), *BaseOffset, *MinimumRequest};
                if (CountedRequest &&
                    (**Child).Output.Registers[CountedRequest->first] ==
                        State.Registers[CountedRequest->first]) {
                  Prefix.Allocation->RequestStride = CountedRequest->second;
                  Prefix.Allocation->RequestCarriers =
                      registerBit(CountedRequest->first);
                }
                for (uint64_t Capture : Prefix.Allocation->Captures)
                  Prefix.rememberAllocationOrder(Capture, *BaseOffset,
                                                 EarlierPointerAllocations);
              }
            }
          }
        }
        Result.Effects.include((**Child).Effects, symbolicInputs(), Program);
        Result.Reads.include((**Child).Reads, symbolicInputs(), Program);
        Result.Instructions += (**Child).Instructions;
        Result.Stores += (**Child).Stores;
        PathHasStore |= (**Child).Stores != 0;
        if ((**Child).MayCopy) {
          if (PathMayCopy) {
            PathCopySlot.reset();
            PathCopySize = 0;
          } else {
            PathCopySlot = (**Child).CopySlot;
            PathCopySize = (**Child).CopySize;
          }
          PathMayCopy = true;
        }
        if (State.CompletedPrefix && (**Child).Output.CompletedPrefix &&
            State.CompletedPrefix->ArraySource ==
                (**Child).Output.CompletedPrefix->ArraySource) {
          const auto &Before = *State.CompletedPrefix;
          auto &After = *(**Child).Output.CompletedPrefix;
          const RegisterValue ArrayMarker{RegisterValue::Kind::Constant, 1, 0};
          const RegisterValue CountMarker{RegisterValue::Kind::Constant, 2, 0};
          if (After.Cells.readValues(After.ArraySource).singleton() ==
                  ArrayMarker &&
              After.Cells.readValues(After.countCell()).singleton() ==
                  CountMarker) {
            uint16_t Saved = 0;
            for (unsigned R = kFirstCalleeSavedRegister;
                 R < kFramePointerRegister; ++R)
              if ((**Child).Output.Registers[R] == State.Registers[R])
                Saved |= registerBit(R);
            // The nested exit restores r6..r9 to its input values. Its
            // callee-local role masks cannot be imported, but the caller's
            // roles on these unchanged registers still denote the same
            // initialized array and boxes.
            After.restoreUnchangedSavedRegisters(Before, Saved);
          }
        }
        if (MergeScalarBranches && State.CompletedPrefix &&
            !CapturedObjectPath) {
          const auto Returned = (**Child).Output.Registers[0].singleton();
          if (Returned.ValueKind == RegisterValue::Kind::SymbolicAddress &&
              (**Child).Output.definesCapture(Returned.Value)) {
            bool HasObjectField = false;
            (**Child).Output.Scratch.Values.visitCells(
                [&](const RegisterValue &Address, const ProvenValueSet &) {
                  HasObjectField |= Address.ValueKind ==
                                        RegisterValue::Kind::SymbolicAddress &&
                                    Address.Value == Returned.Value;
                });
            if (HasObjectField)
              CapturedObjectPath = ++NextPath;
          }
        }
        State = std::move((**Child).Output);
        if (MatchedBump && State.CompletedPrefix &&
            State.CompletedPrefix->Allocation) {
          const auto *Spill = Index.find(Instruction->Slot + 1);
          if (Spill && Spill->Op == Operation::Store &&
              Spill->Form == OperandForm::StoreReg &&
              Spill->Width == kDoubleWordBitWidth &&
              Spill->Dst == kFramePointerRegister && Spill->Src == 0) {
            const auto Address = memoryAddress(
                State.Registers[kFramePointerRegister].singleton(),
                Spill->Offset);
            if (Address &&
                State.Scratch.Values.canModelRange(*Address, sizeof(uint64_t)))
              // The allocator result is reloaded through this cell in
              // counted copies. Keep the proved pointer when the finite
              // scalar table evicts unrelated copied fields.
              State.Scratch.Values.preferCells({*Address});
          }
        }
        // The indirect call has consumed this path's object-specific target.
        // Its successor may conservatively join different returned objects;
        // keeping their discriminator would replay the shared tail for each.
        if (Instruction->Call == CallKind::Indirect)
          CapturedObjectPath = 0;
      } else if (Instruction->Call == CallKind::Syscall &&
                 Instruction->Syscall &&
                 Instruction->Syscall->ReturnKind != SyscallReturnKind::Never &&
                 Program.isSyscallRegistered(Instruction->SyscallHash) &&
                 preservesCallerMemory(Instruction->Syscall->ID)) {
        // Read-only caller-memory syscalls leave the checked heap and frame
        // intact. CPI may still update serialized account data, so expose a
        // conservative input-region effect and let the canonical transfer
        // clear validated-input facts before any later use.
        if (hasEffect(Instruction->Syscall->Effects, SyscallEffect::CPI)) {
          MemoryEffects InputEffect;
          InputEffect.addWrite({RegisterValue::Kind::Constant, kInputStart, 0},
                               kMemoryRegionSize, Program);
          Result.Effects.include(InputEffect, symbolicInputs(), Program);
          State.InputWrites.include(InputEffect, symbolicInputs(), Program);
          State.InputSpills.clear();
          PathHasStore = true;
        }
        Result.Reads.Unknown = true;
        transferTaggedMemory(*Instruction, State);
        transferValues(*Instruction, State);
      } else if (Instruction->Call != CallKind::None) {
        const auto Length = State.Registers[3].singleton();
        if (FixedMemory || Instruction->Call != CallKind::Syscall ||
            !Instruction->Syscall ||
            (Instruction->Syscall->ID != Syscall::Memcpy &&
             Instruction->Syscall->ID != Syscall::Memmove) ||
            Length.ValueKind != RegisterValue::Kind::Constant ||
            Length.Value > kMaxModeledScratchBytes)
          return std::optional<MemoryPathInstantiation>{};
        const auto Source = State.Origins[2].singleton();
        const auto Destination = State.Origins[1].singleton();
        std::optional<CompletedArrayPrefix> CopyPrefix;
        const bool StackDestination =
            State.CompletedPrefix && !State.Registers[1].unknown() &&
            llvm::all_of(State.Registers[1].values(),
                         [](const RegisterValue &Value) {
                           return Value.ValueKind ==
                                      RegisterValue::Kind::StackAddress &&
                                  Value.Value > kRegisterCount;
                         }) &&
            !mayWriteHeapRegion(State.Registers[1], 0, Length.Value,
                                State.Scratch.Values) &&
            !mayWriteInputRegion(State.Registers[1], 0, Length.Value,
                                 State.Scratch.Values);
        if (State.CompletedPrefix &&
            (StackDestination || State.CompletedPrefix->writeInsideAllocation(
                                     State.Registers[1], 0, Length.Value))) {
          CopyPrefix = std::move(*State.CompletedPrefix);
          State.CompletedPrefix.reset();
          if (CopyPrefix->BoxFields &&
              mayWriteCheckedBoxFields(State.Registers[1], 0, Length.Value,
                                       State.Scratch.Values))
            CopyPrefix->BoxFields = 0;
          CopyPrefix->Cells.refineCapturedRanges(State.Scratch.Values);
          const auto CopySource = memoryAddress(State.Registers[2].singleton());
          const auto CopyDestination =
              memoryAddress(State.Registers[1].singleton());
          if (CopySource && CopyDestination &&
              CopySource->ValueKind == RegisterValue::Kind::StackAddress &&
              (CopyDestination->ValueKind ==
                   RegisterValue::Kind::StackAddress ||
               CopyDestination->ValueKind ==
                   RegisterValue::Kind::SymbolicAddress) &&
              State.Scratch.Values.canModelRange(*CopySource, Length.Value) &&
              State.Scratch.Values.canModelRange(*CopyDestination,
                                                 Length.Value))
            CopyPrefix->copyPointerMarkers(*CopySource, *CopyDestination,
                                           Length.Value);
          else
            for (const auto &Address : possibleValues(State.Registers[1]))
              CopyPrefix->Cells.invalidate(Address, Length.Value);
          if (CopyPrefix->Cells.readValues(CopyPrefix->ArraySource)
                      .singleton() !=
                  RegisterValue{RegisterValue::Kind::Constant, 1, 0} ||
              CopyPrefix->Cells.readValues(CopyPrefix->countCell())
                      .singleton() !=
                  RegisterValue{RegisterValue::Kind::Constant, 2, 0})
            CopyPrefix.reset();
        }
        const uint64_t BeforeBytes =
            sizeof(MemoryEffects) +
            State.InputWrites.Writes.capacity() * sizeof(MemoryWrite);
        if (auto Error = retain(BeforeBytes))
          return std::move(Error);
        const auto ReleaseBefore =
            llvm::scope_exit([&] { RetainedBytes -= BeforeBytes; });
        const auto Before = State.InputWrites;
        for (const auto &Address : possibleValues(State.Origins[1]))
          Result.Effects.addWrite(Address, Length.Value, Program,
                                  CapturedAddresses.get());
        for (const auto &Address : possibleValues(State.Origins[2]))
          if (Address.ValueKind != RegisterValue::Kind::Constant ||
              !Program.ExecutableImage.findRegion(Address.Value, Length.Value,
                                                  true))
            Result.Reads.addWrite(Address, Length.Value, Program,
                                  CapturedAddresses.get());
        State.InputWrites.include(Result.Effects, symbolicInputs(), Program);
        State.InputSpills.clear();
        transferTaggedMemory(*Instruction, State);
        transferValues(*Instruction, State, false,
                       CopyPrefix ? &*CopyPrefix : nullptr);
        if (CopyPrefix) {
          const uint16_t Clobbered =
              (uint16_t{1} << callClobberedRegisterCount(Instruction->Call)) -
              1;
          CopyPrefix->forgetRegisters(Clobbered);
          State.CompletedPrefix = std::move(CopyPrefix);
        }
        State.Postconditions.recordInputCopy(Source, Destination, Length.Value,
                                             Before);
        if (PathMayCopy) {
          PathCopySlot.reset();
          PathCopySize = 0;
        } else {
          PathCopySlot = Slot;
          PathCopySize = Length.Value;
        }
        PathMayCopy = true;
      } else {
        if (Instruction->Op == Operation::Load)
          addMemoryReadEffects(Result.Reads, *Instruction, State);
        if (Instruction->Op == Operation::Store) {
          if (State.CompletedPrefix && Instruction->Offset == 0 &&
              llvm::any_of(State.Registers[Instruction->Dst].values(),
                           [](const RegisterValue &Value) {
                             return Value.ValueKind ==
                                        RegisterValue::Kind::Constant &&
                                    Value.Value < kBytecodeStart;
                           })) {
            std::optional<ProvenValueSet> ReturningDestinations;
            for (const auto &Value :
                 State.Registers[Instruction->Dst].values()) {
              // The low VM region is bytecode or read-only data. A store
              // through it faults before this path can return to the caller.
              if (Value.ValueKind == RegisterValue::Kind::Constant &&
                  Value.Value < kBytecodeStart)
                continue;
              if (!ReturningDestinations)
                ReturningDestinations = Value;
              else
                ReturningDestinations->join(Value);
            }
            if (!ReturningDestinations) {
              if (!MergeScalarBranches)
                return std::optional<MemoryPathInstantiation>{};
              ReturnedThisBlock = true;
              break;
            }
            State.Registers[Instruction->Dst] =
                std::move(*ReturningDestinations);
          }
          addMemoryAccessEffects(Result.Effects, *Instruction, State,
                                 Instruction->Dst);
          State.InputWrites.include(Result.Effects, symbolicInputs(), Program);
          State.InputSpills.clear();
          ++Result.Stores;
          PathHasStore = true;
        }
        if (Instruction->Op == Operation::Store && State.CompletedPrefix &&
            State.Registers[Instruction->Src].unknown()) {
          const auto &Prefix = *State.CompletedPrefix;
          const auto Bit = registerBit(Instruction->Src);
          const bool Record =
              (Prefix.NonemptyOriginalCount && (Prefix.ArrayRegisters & Bit)) ||
              (Prefix.NextRecordRegisters & Bit) ||
              (Prefix.Iterator &&
               (Prefix.Iterator->CurrentRecordRegisters & Bit));
          if (Record)
            State.Registers[Instruction->Src] = unsignedRangeValue(
                {kHeapStart + sizeof(uint64_t), CheckedHeapTop - 48});
        }
        if (FixedMemory) {
          if (auto Error = captureStoredReturn(*GenericContexts.at(Entry),
                                               *Instruction, State, Bind))
            return std::move(Error);
          if (auto Error = transferCaptured(*GenericContexts.at(Entry),
                                            *Instruction, State, nullptr, Bind))
            return std::move(Error);
        } else {
          transferTaggedMemory(*Instruction, State);
          transferValues(*Instruction, State);
        }
      }

      if (Sum && StridedEndCount < StridedEnds.size()) {
        const auto &[Base, Bound] = *Sum;
        const auto BaseRange = State.Scratch.Values.valueRange(Base);
        const uint64_t Minimum = Bound.Count.Lower * Bound.Step;
        const uint64_t Maximum = Bound.Count.Upper * Bound.Step;
        if (BaseRange && BaseRange->Lower <= BaseRange->Upper &&
            BaseRange->Upper <= UINT64_MAX - Maximum) {
          if (Minimum == Maximum) {
            // The ordinary scalar transfer keeps an exact product as an
            // offset of the original allocation. Replacing it with a fresh
            // capture would discard that allocation's alias and extent facts.
            const auto End = State.Registers[Instruction->Dst].singleton();
            const auto Difference =
                State.Scratch.Values.capturedDifference(End, Base);
            if (End.ValueKind == RegisterValue::Kind::SymbolicAddress &&
                End.Value == Base.Value && Difference &&
                Difference->Lower == Maximum && Difference->Upper == Maximum &&
                llvm::none_of(
                    llvm::ArrayRef(StridedEnds).take_front(StridedEndCount),
                    [&](const StridedEnd &Known) {
                      return Known.Capture == End.Value &&
                             Known.EndOffset == End.Offset;
                    }))
              StridedEnds[StridedEndCount++] = {End.Value, End.Offset, Base,
                                                Bound.Step, Maximum};
          } else {
            auto End = captureAddress(
                Owner.ID, Instruction->Slot, Base.Value,
                {BaseRange->Lower + Minimum, BaseRange->Upper + Maximum});
            if (!End)
              return End.takeError();
            State.Registers[Instruction->Dst] = *End;
            State.Origins[Instruction->Dst] = *End;
            State.Scratch.Values.refineCapturedDifference(*End, Base,
                                                          {Minimum, Maximum});
            State.defineCapture(End->Value);
            if (llvm::none_of(
                    llvm::ArrayRef(StridedEnds).take_front(StridedEndCount),
                    [&](const StridedEnd &Known) {
                      return Known.Capture == End->Value &&
                             Known.EndOffset == End->Offset;
                    }))
              StridedEnds[StridedEndCount++] = {End->Value, End->Offset, Base,
                                                Bound.Step, Maximum};
          }
        }
      }

      if (auto Error = RetainState())
        return std::move(Error);
    }
    auto Selected = knownBranchSuccessor(
        Last, State, MergeScalarBranches && Input.CompletedPrefix.has_value());
    if (MergeScalarBranches) {
      bool HasSuccessor = false;
      bool SkippedNonReturning = false;
      if (!ReturnedThisBlock)
        for (size_t E = Offsets[BlockID]; E < Offsets[BlockID + 1]; ++E) {
          size_t Next = Successors[E];
          size_t NextSlot = Program.Med.Blocks[Next].StartSlot;
          if (Selected && NextSlot != *Selected)
            continue;
          // A path with no matched guest return cannot contribute memory
          // effects to this return-only replay. The global reachability pass
          // already includes every direct call and the selected runtime's
          // Never syscalls in that proof.
          if (!MayReturnFromBlock[Next]) {
            SkippedNonReturning = true;
            continue;
          }
          uint64_t Temporary = stateBytes(State);
          if (auto Error = retain(Temporary))
            return std::move(Error);
          const auto ReleaseTemporary =
              llvm::scope_exit([&] { RetainedBytes -= Temporary; });
          ContextState Successor = State;
          auto Reachable = refineTaggedBranch(Owner, Block, NextSlot, Successor,
                                              ReplayTagAddress, ReplayTagWidth);
          if (!Reachable)
            return Reachable.takeError();
          if (!*Reachable)
            continue;
          if (auto Error = refineLoadedEquality(Block, NextSlot, Successor))
            return std::move(Error);
          if (UnknownRead) {
            auto Refined = refineSubtractionGuard(
                Block, Index, NextSlot, Successor, [&] { return visit(); });
            if (!Refined)
              return Refined.takeError();
            if (!*Refined)
              continue;
          }
          if (!refineAddressBranch(Block, Index, NextSlot, Successor, Program,
                                   *CapturedAddresses, ReturnCarriers[Next],
                                   FixedMemory, UnknownRead))
            continue;
          if (Last && Last->Width == kDoubleWordBitWidth &&
              Last->Semantics.Source == OperandSourceKind::SourceRegister &&
              (Last->Op == Operation::Eq || Last->Op == Operation::Ne) &&
              Last->BranchTarget &&
              (NextSlot == *Last->BranchTarget) !=
                  (Last->Op == Operation::Eq) &&
              Successor.CompletedPrefix &&
              Successor.CompletedPrefix->Allocation) {
            auto &Allocation = *Successor.CompletedPrefix->Allocation;
            const auto RefineRequestMinimum = [&](unsigned Request,
                                                  unsigned Compared) {
              if (!(Allocation.RequestCarriers & registerBit(Request)) ||
                  !Allocation.RequestStride)
                return;
              const auto Offset = Successor.Registers[Compared].singleton();
              if (Offset.ValueKind != RegisterValue::Kind::Constant ||
                  Offset.Value % Allocation.RequestStride ||
                  Offset.Value > Allocation.MinimumBytes ||
                  Offset.Value > CheckedHeapBytes ||
                  Allocation.RequestStride > CheckedHeapBytes - Offset.Value)
                return;
              // The checked allocation has R bytes and R is a multiple of
              // Stride. R >= Offset was already proved. On this unequal edge,
              // the next possible R is at least Offset + Stride.
              Allocation.MinimumBytes =
                  std::max(Allocation.MinimumBytes,
                           Offset.Value + Allocation.RequestStride);
            };
            RefineRequestMinimum(Last->Dst, Last->Src);
            RefineRequestMinimum(Last->Src, Last->Dst);
          }
          if (Last && Last->Width == kDoubleWordBitWidth &&
              Last->Semantics.Source == OperandSourceKind::SourceRegister &&
              (Last->Op == Operation::Eq || Last->Op == Operation::Ne)) {
            const bool Equal = (NextSlot == *Last->BranchTarget) ==
                               (Last->Op == Operation::Eq);
            const auto NarrowStridedEnd = [&](unsigned CursorRegister,
                                              unsigned EndRegister) -> bool {
              const auto Cursor =
                  Successor.Registers[CursorRegister].singleton();
              const auto End = Successor.Registers[EndRegister].singleton();
              if (Cursor.ValueKind != RegisterValue::Kind::SymbolicAddress ||
                  End.ValueKind != RegisterValue::Kind::SymbolicAddress)
                return true;
              const auto Known =
                  llvm::find_if(llvm::ArrayRef<StridedEnd>(StridedEnds.data(),
                                                           StridedEndCount),
                                [&](const StridedEnd &Candidate) {
                                  return Candidate.Capture == End.Value &&
                                         Candidate.EndOffset == End.Offset &&
                                         Candidate.Base.Value == Cursor.Value;
                                });
              if (Known == StridedEnds.data() + StridedEndCount)
                return true;
              int64_t Displacement;
              if (llvm::SubOverflow(Cursor.Offset, Known->Base.Offset,
                                    Displacement) ||
                  Displacement < 0 || uint64_t(Displacement) % Known->Step)
                return true;
              const auto Difference =
                  Successor.Scratch.Values.capturedDifference(End, Known->Base);
              if (!Difference || Difference->Lower > Difference->Upper ||
                  Difference->Upper > Known->Maximum)
                return true;
              const uint64_t Offset = uint64_t(Displacement);
              if (Equal) {
                if (Offset < Difference->Lower || Offset > Difference->Upper)
                  return false;
                Successor.Scratch.Values.refineCapturedDifference(
                    End, Known->Base, {Offset, Offset});
              } else if (Offset == Difference->Lower) {
                if (Difference->Lower == Difference->Upper ||
                    Known->Step > Difference->Upper - Offset)
                  return false;
                // The matched multiplication made every end displacement a
                // multiple of Step. Equality failed at the least remaining
                // offset, so the next possible end is one stride later.
                Successor.Scratch.Values.refineCapturedDifference(
                    End, Known->Base,
                    {Offset + Known->Step, Difference->Upper});
              }
              return true;
            };
            if (!NarrowStridedEnd(Last->Dst, Last->Src) ||
                !NarrowStridedEnd(Last->Src, Last->Dst))
              continue;
          }
          // A proven decrement latch can have forward exits that reverse
          // postorder ranks as backedges of an enclosing loop. Explore only
          // exits to the instruction immediately after that latch. Every
          // backward bytecode edge encountered after the counted loop still
          // needs its own proof, so an enclosing retry cannot be skipped.
          const bool CountedExit =
              Last && Last->Width == kDoubleWordBitWidth &&
              (Last->Op == Operation::Eq || Last->Op == Operation::Ne) &&
              llvm::any_of(llvm::ArrayRef<CountedLoop>(CountedLoops.data(),
                                                       CountedLoopCount),
                           [&](const CountedLoop &Loop) {
                             return Block.StartSlot >= Loop.HeaderSlot &&
                                    Block.StartSlot <= Loop.LatchSlot &&
                                    NextSlot == Loop.LatchSlot + 1;
                           });
          // The signed guard immediately after a proved equality-loop header
          // can have a forward fallthrough with an earlier postorder rank.
          // Continue only while its complete nonnegative counter remains
          // strictly below every possible bound. The equality latch still
          // proves each actual backward edge separately.
          const bool CountedGuardContinuation =
              Last && Last->Op == Operation::SGe &&
              Last->Width == kDoubleWordBitWidth &&
              Last->Semantics.Source == OperandSourceKind::SourceRegister &&
              Last->BranchTarget && NextSlot == Last->Slot + 1 &&
              llvm::any_of(
                  llvm::ArrayRef<CountedLoop>(CountedLoops.data(),
                                              CountedLoopCount),
                  [&](const CountedLoop &Loop) {
                    if (Last->Slot != Loop.HeaderSlot + 1 ||
                        NextSlot >= Loop.LatchSlot ||
                        *Last->BranchTarget <= Loop.LatchSlot)
                      return false;
                    const auto *Latch = Index.find(Loop.LatchSlot);
                    if (!Latch || Latch->Op != Operation::Eq ||
                        !Latch->BranchTarget ||
                        *Latch->BranchTarget != Loop.HeaderSlot)
                      return false;
                    const auto Counter =
                        Successor.Registers[Last->Dst].singleton();
                    const auto Bound =
                        Successor.Registers[Last->Src].singleton();
                    const auto CounterRange =
                        Successor.Scratch.Values.valueRange(Counter);
                    const auto BoundRange =
                        Successor.Scratch.Values.valueRange(Bound);
                    return (Counter.ValueKind ==
                                RegisterValue::Kind::Constant ||
                            Counter.ValueKind ==
                                RegisterValue::Kind::UnsignedRange) &&
                           (Bound.ValueKind == RegisterValue::Kind::Constant ||
                            Bound.ValueKind ==
                                RegisterValue::Kind::UnsignedRange) &&
                           CounterRange && BoundRange &&
                           CounterRange->Lower <= CounterRange->Upper &&
                           BoundRange->Lower >= 1 &&
                           BoundRange->Lower <= BoundRange->Upper &&
                           CounterRange->Upper < BoundRange->Lower &&
                           BoundRange->Upper <= kMaxInstructionAccountCount;
                  });
          if ((BlockOrder[Next] <= BlockOrder[BlockID] && !CountedExit &&
               !CountedGuardContinuation) ||
              (CountedLoopCount && NextSlot <= Block.StartSlot)) {
            bool CountedBackedge = false;
            unsigned CountedBackedgeRegister = 0;
            if (Last && Last->Slot > Block.StartSlot &&
                Last->Op == Operation::Ne &&
                Last->Width == kDoubleWordBitWidth &&
                Last->Semantics.Source == OperandSourceKind::Immediate &&
                normalizeImmediate(Last->Immediate,
                                   Last->Semantics.Immediate) == 0 &&
                NextSlot == *Last->BranchTarget) {
              const auto *Previous = Index.find(Last->Slot - 1);
              const auto Counter = Successor.Registers[Last->Dst].singleton();
              const auto Range = Successor.Scratch.Values.valueRange(Counter);
              CountedBackedge =
                  Previous && Previous->Width == kDoubleWordBitWidth &&
                  Previous->Form == OperandForm::DstImm &&
                  Previous->Dst == Last->Dst &&
                  ((Previous->Op == Operation::Add &&
                    normalizeImmediate(Previous->Immediate,
                                       Previous->Semantics.Immediate) ==
                        UINT64_MAX) ||
                   (Previous->Op == Operation::Sub &&
                    normalizeImmediate(Previous->Immediate,
                                       Previous->Semantics.Immediate) == 1)) &&
                  (Counter.ValueKind == RegisterValue::Kind::Constant ||
                   Counter.ValueKind == RegisterValue::Kind::UnsignedRange) &&
                  Range && Range->Lower >= 1 && Range->Lower <= Range->Upper &&
                  Range->Upper <= kMaxInstructionAccountCount;
              if (CountedBackedge)
                CountedBackedgeRegister = Last->Dst;
            }
            if (!CountedBackedge && Last && Last->Slot > Block.StartSlot &&
                Last->Op == Operation::UGt &&
                Last->Width == kDoubleWordBitWidth &&
                Last->Semantics.Source == OperandSourceKind::SourceRegister &&
                Last->Dst != Last->Src && Last->BranchTarget &&
                NextSlot == *Last->BranchTarget) {
              const auto *Previous = Index.find(Last->Slot - 1);
              const auto Counter = Successor.Registers[Last->Src].singleton();
              const auto Bound = Successor.Registers[Last->Dst].singleton();
              const auto CounterRange =
                  Successor.Scratch.Values.valueRange(Counter);
              const auto BoundRange =
                  Successor.Scratch.Values.valueRange(Bound);
              bool StableBody = NextSlot <= Last->Slot - 1;
              for (size_t BodySlot = NextSlot;
                   StableBody && BodySlot < Last->Slot - 1; ++BodySlot) {
                const auto *Body = Index.find(BodySlot);
                StableBody &=
                    !Body ||
                    (Body->Call == CallKind::None &&
                     (!Body->Semantics.WritesDestination ||
                      (Body->Dst != Last->Src && Body->Dst != Last->Dst)));
              }
              CountedBackedge =
                  StableBody && Previous &&
                  Previous->Width == kDoubleWordBitWidth &&
                  Previous->Form == OperandForm::DstImm &&
                  Previous->Dst == Last->Src &&
                  Previous->Op == Operation::Add &&
                  normalizeImmediate(Previous->Immediate,
                                     Previous->Semantics.Immediate) == 1 &&
                  (Counter.ValueKind == RegisterValue::Kind::Constant ||
                   Counter.ValueKind == RegisterValue::Kind::UnsignedRange) &&
                  (Bound.ValueKind == RegisterValue::Kind::Constant ||
                   Bound.ValueKind == RegisterValue::Kind::UnsignedRange) &&
                  CounterRange && BoundRange && CounterRange->Lower >= 1 &&
                  CounterRange->Upper < BoundRange->Lower &&
                  BoundRange->Upper <= kMaxInstructionAccountCount;
              if (CountedBackedge)
                CountedBackedgeRegister = Last->Src;
            }
            // A bytewise equality latch can return to an increment at the
            // loop header. Its immediately following signed guard exits at
            // the positive length bound; the straight body preserves both
            // registers. The selected latch state must already be below
            // every possible bound, so the next increment cannot wrap.
            if (!CountedBackedge && Last && Last->Op == Operation::Eq &&
                Last->Width == kDoubleWordBitWidth && Last->BranchTarget &&
                NextSlot == *Last->BranchTarget && NextSlot + 2 < Last->Slot) {
              const auto *Increment = Index.find(NextSlot);
              const auto *Guard = Index.find(NextSlot + 1);
              if (Increment && Guard && Increment->Op == Operation::Add &&
                  Increment->Form == OperandForm::DstImm &&
                  Increment->Width == kDoubleWordBitWidth &&
                  Increment->SlotWidth == 1 &&
                  normalizeImmediate(Increment->Immediate,
                                     Increment->Semantics.Immediate) == 1 &&
                  Guard->Op == Operation::SGe &&
                  Guard->Width == kDoubleWordBitWidth &&
                  Guard->Semantics.Source ==
                      OperandSourceKind::SourceRegister &&
                  Guard->Dst == Increment->Dst && Guard->Src != Guard->Dst &&
                  Guard->BranchTarget && *Guard->BranchTarget > Last->Slot) {
                const auto Counter =
                    Successor.Registers[Increment->Dst].singleton();
                const auto Bound = Successor.Registers[Guard->Src].singleton();
                const auto CounterRange =
                    Successor.Scratch.Values.valueRange(Counter);
                const auto BoundRange =
                    Successor.Scratch.Values.valueRange(Bound);
                bool StableBody = true;
                for (size_t BodySlot = NextSlot + 2;
                     StableBody && BodySlot < Last->Slot; ++BodySlot) {
                  const auto *Body = Index.find(BodySlot);
                  StableBody =
                      Body && Body->Call == CallKind::None &&
                      Body->Semantics.Terminator == TerminatorKind::None &&
                      (!Body->Semantics.WritesDestination ||
                       (Body->Dst != Increment->Dst &&
                        Body->Dst != Guard->Src));
                }
                CountedBackedge =
                    StableBody &&
                    (Counter.ValueKind == RegisterValue::Kind::Constant ||
                     Counter.ValueKind == RegisterValue::Kind::UnsignedRange) &&
                    (Bound.ValueKind == RegisterValue::Kind::Constant ||
                     Bound.ValueKind == RegisterValue::Kind::UnsignedRange) &&
                    CounterRange && BoundRange && BoundRange->Lower >= 1 &&
                    CounterRange->Upper < BoundRange->Lower &&
                    BoundRange->Upper <= kMaxInstructionAccountCount;
                if (CountedBackedge)
                  CountedBackedgeRegister = Increment->Dst;
              }
            }
            if (!FixedMemory || !Input.CompletedPrefix ||
                (!StridedEndCount && !CountedBackedge))
              return std::optional<MemoryPathInstantiation>{};
            if (CountedBackedge && CountedLoopCount < CountedLoops.size() &&
                llvm::none_of(
                    llvm::ArrayRef<CountedLoop>(CountedLoops.data(),
                                                CountedLoopCount),
                    [&](const CountedLoop &Loop) {
                      return Loop.HeaderSlot == NextSlot &&
                             Loop.LatchSlot == Last->Slot;
                    }))
              CountedLoops[CountedLoopCount++] = {NextSlot, Last->Slot,
                                                  CountedBackedgeRegister};
            ReplayedBackedge = true;
          }
          HasSuccessor = true;
          const uint64_t SuccessorBytes = stateBytes(Successor);
          if (SuccessorBytes > Temporary) {
            if (auto Error = retain(SuccessorBytes - Temporary))
              return std::move(Error);
          } else {
            RetainedBytes -= Temporary - SuccessorBytes;
          }
          Temporary = SuccessorBytes;
          // Keep tag-producing arms separate through a common return tail.
          // Joining their payload cells before collecting cases would erase
          // the relation between a status word and its pointer/length.
          std::optional<uint64_t> KnownTag;
          if (ReplayTagAddress) {
            const auto Tag = Successor.Scratch.Values
                                 .readValues(*ReplayTagAddress, ReplayTagWidth)
                                 .singleton();
            if (Tag.ValueKind == RegisterValue::Kind::Constant)
              KnownTag = Tag.Value;
          }
          // A known identical tag can share a conservative state join. An
          // object-bearing path is already partitioned by its object identity,
          // so branches of that same object can join before its tag is set.
          // Keep different tags and other unknown-tag paths apart until
          // their returning payloads can be assigned to cases.
          // Joining distinct iterations can exceed the four-value limit and
          // erase a ranking witness. Within a proved loop, paths with the
          // same exact active counters can conservatively join. A missing
          // counter or a path beyond the loop keeps its own identity.
          CountedPathCounters CountedCounters{};
          bool HasActiveCountedLoop = false;
          bool ExactCountedPath = true;
          for (size_t I = 0; I < CountedLoopCount; ++I) {
            const auto &Loop = CountedLoops[I];
            if (NextSlot < Loop.HeaderSlot || NextSlot > Loop.LatchSlot)
              continue;
            HasActiveCountedLoop = true;
            const auto Counter =
                Successor.Registers[Loop.CounterRegister].singleton();
            if (Counter.ValueKind != RegisterValue::Kind::Constant ||
                Counter.Value > kMaxInstructionAccountCount) {
              ExactCountedPath = false;
              break;
            }
            CountedCounters[I] = uint16_t(Counter.Value + 1);
          }
          const size_t PathDiscriminator =
              HasActiveCountedLoop && ExactCountedPath ? 0
              : CountedLoopCount                       ? ++NextPath
              : ReplayTagAddress && !KnownTag && !CapturedObjectPath
                  ? (size_t{1} << (std::numeric_limits<size_t>::digits - 1)) |
                        (Last ? Last->Slot : EntrySlot)
              : UnknownRead && !CapturedObjectPath ? ++NextPath
                                                   : 0;
          const PendingKey Key{BlockOrder[Next],
                               Next,
                               {PathDiscriminator, CountedCounters},
                               PathCopySlot,
                               PathCopySize,
                               PathMayCopy,
                               PathHasStore,
                               CapturedObjectPath,
                               KnownTag};
          const auto It = Pending.find(Key);
          if (It == Pending.end()) {
            if (auto Error = retain(PendingOverhead))
              return std::move(Error);
            PendingBytes += Temporary + PendingOverhead;
            Pending.emplace(Key, std::move(Successor));
            Temporary = 0;
          } else {
            const uint64_t OldBytes = stateBytes(It->second);
            if (auto Error = joinStates(It->second, Successor))
              return std::move(Error);
            const uint64_t NewBytes = stateBytes(It->second);
            if (NewBytes > OldBytes) {
              if (auto Error = retain(NewBytes - OldBytes))
                return std::move(Error);
              PendingBytes += NewBytes - OldBytes;
            } else {
              RetainedBytes -= OldBytes - NewBytes;
              PendingBytes -= OldBytes - NewBytes;
            }
          }
        }
      if (!ReturnedThisBlock && !HasSuccessor) {
        if (!SkippedNonReturning)
          return std::optional<MemoryPathInstantiation>{};
        ReturnedThisBlock = true;
      }
      if (Pending.empty()) {
        if (!Returned)
          return std::optional<MemoryPathInstantiation>{};

        // A caller-observed tag is useful even when every returning path has
        // the same tag. The scalar join can forget its output cell while the
        // per-path cases still prove that value and its associated payload.
        if (ReplayTagged && (ReplayTagged->Cases.size() > 1 || WatchedTag)) {
          for (const auto &Case : ReplayTagged->Cases)
            for (uint64_t Capture : Case.DefinedCaptures)
              if (!std::binary_search(Input.DefinedCaptures.begin(),
                                      Input.DefinedCaptures.end(), Capture)) {
                const auto Position = std::lower_bound(
                    ReplayTagged->ConditionalCaptures.begin(),
                    ReplayTagged->ConditionalCaptures.end(), Capture);
                if (Position == ReplayTagged->ConditionalCaptures.end() ||
                    *Position != Capture)
                  ReplayTagged->ConditionalCaptures.insert(Position, Capture);
              }
          Returned->Tagged = std::move(ReplayTagged);
          const uint64_t Bytes = stateBytes(*Returned);
          if (Bytes > ReturnBytes) {
            if (auto Error = retain(Bytes - ReturnBytes))
              return std::move(Error);
          } else {
            RetainedBytes -= ReturnBytes - Bytes;
          }
          ReturnBytes = Bytes;
          RetainedBytes -= ReplayTaggedBytes;
          ReplayTaggedBytes = 0;
        }
        State = std::move(*Returned);

        if (UniformReturnedCopy) {
          Result.CopySlot = ReturnedCopy->first;
          Result.CopySize = ReturnedCopy->second;
        }
        Result.MayCopy = ReturnedMayCopy;
        if (auto Error = RetainState())
          return std::move(Error);
        RememberPath(Result);
        return std::optional<MemoryPathInstantiation>(std::move(Result));
      }
      const auto Next = Pending.begin();
      BlockID = std::get<1>(Next->first);
      PathCopySlot = std::get<3>(Next->first);
      PathCopySize = std::get<4>(Next->first);
      PathMayCopy = std::get<5>(Next->first);
      PathHasStore = std::get<6>(Next->first);
      CapturedObjectPath = std::get<7>(Next->first);
      const uint64_t Bytes = stateBytes(Next->second) + PendingOverhead;
      State = std::move(Next->second);
      Pending.erase(Next);
      PendingBytes -= Bytes;
      RetainedBytes -= Bytes;
      if (auto Error = RetainState())
        return std::move(Error);
      continue;
    }
    bool SelectedReturning = false;
    if (!Selected && Last &&
        Last->Semantics.Terminator == TerminatorKind::ConditionalJump) {
      // A failed allocation may terminate instead of returning to this
      // caller. Its writes cannot affect a returning path. Select the sole
      // structurally returning successor, then refine its branch predicate.
      for (size_t E = Offsets[BlockID]; E < Offsets[BlockID + 1]; ++E) {
        const size_t Candidate = Successors[E];
        if (!MayReturnFromBlock[Candidate])
          continue;
        if (Selected)
          return std::optional<MemoryPathInstantiation>{};
        Selected = Program.Med.Blocks[Candidate].StartSlot;
        SelectedReturning = true;
      }
      if (!Selected)
        return std::optional<MemoryPathInstantiation>{};
    }
    std::optional<size_t> Next;
    for (size_t E = Offsets[BlockID]; E < Offsets[BlockID + 1]; ++E) {
      const size_t Candidate = Successors[E];
      if (Selected && Program.Med.Blocks[Candidate].StartSlot != *Selected)
        continue;
      if (Next)
        return std::optional<MemoryPathInstantiation>{};
      Next = Candidate;
    }
    if (!Next)
      return std::optional<MemoryPathInstantiation>{};
    if (SelectedReturning) {
      const size_t NextSlot = Program.Med.Blocks[*Next].StartSlot;
      auto Reachable = refineTaggedBranch(Owner, Block, NextSlot, State,
                                          ReplayTagAddress, ReplayTagWidth);
      if (!Reachable)
        return Reachable.takeError();
      if (!*Reachable)
        return std::optional<MemoryPathInstantiation>{};
      if (auto Error = refineLoadedEquality(Block, NextSlot, State))
        return std::move(Error);
      if (!refineAddressBranch(Block, Index, NextSlot, State, Program,
                               *CapturedAddresses, ReturnCarriers[*Next],
                               FixedMemory, false))
        return std::optional<MemoryPathInstantiation>{};
    }
    BlockID = *Next;
  }
}

llvm::Expected<bool> ContextFlow::callTarget(FunctionContext &Context,
                                             const MedInstruction &Instruction,
                                             ContextState &State,
                                             bool Collect) {
  const bool InputBytesIntactBefore = State.ValidatedInputBytesIntact;
  const bool InputLayoutIntactBefore = State.ValidatedInputLayoutIntact;
  const bool CountWordIntactBefore = State.ValidatedInputCountWordIntact;
  const bool InputHasAccountBefore = State.ValidatedInputHasAccount;
  const bool InputEmptyBefore = State.ValidatedInputEmpty;
  const uint16_t AccountCountCarriersBefore =
      State.ValidatedAccountCountCarriers;
  const auto CheckedIndexBefore = State.CheckedIndex;

  auto CompletedBefore = State.CompletedPrefix;
  const auto HeapCursorBefore =
      State.Scratch.Values.readValues(kHeapStart).singleton();
  constexpr uint64_t MaxArrayRequest = 48 * kMaxInstructionAccountCount;
  const auto ArrayRequest =
      State.Scratch.Values.valueRange(State.Registers[1].singleton());
  const bool FreshBoundedAllocation =
      Options.AssumeZeroHeapWord && InputLayoutIntactBefore &&
      CountWordIntactBefore && InputHasAccountBefore &&
      (State.ValidatedArraySizeCarriers & registerBit(1)) &&
      State.Scratch.Values.readValues(kHeapStart).singleton() ==
          RegisterValue{RegisterValue::Kind::Constant, 0, 0} &&
      ArrayRequest && ArrayRequest->Lower >= 1 &&
      ArrayRequest->Upper <= MaxArrayRequest &&
      State.Registers[2].singleton() ==
          RegisterValue{RegisterValue::Kind::Constant, 8, 0};
  State.ValidatedArraySizeCarriers = 0;
  const auto BoxRequest = State.Registers[1].singleton();
  const bool FirstBoxRequest =
      CheckedIndexBefore && CheckedIndexBefore->ArrayBase &&
      CheckedIndexBefore->InitializedPrefix &&
      CheckedIndexBefore->HeapCursorEnvelope &&
      !CheckedIndexBefore->RecordCommittedForNext &&
      CheckedIndexBefore->HeapCursorStage == 0 &&
      BoxRequest == RegisterValue{RegisterValue::Kind::Constant, 32, 0};
  const bool SecondBoxRequest =
      CheckedIndexBefore && CheckedIndexBefore->ArrayBase &&
      CheckedIndexBefore->InitializedPrefix &&
      CheckedIndexBefore->HeapCursorEnvelope &&
      !CheckedIndexBefore->RecordCommittedForNext &&
      CheckedIndexBefore->HeapCursorStage == 32 &&
      CheckedIndexBefore->FreshFirst &&
      BoxRequest == RegisterValue{RegisterValue::Kind::Constant, 40, 0};
  const bool BoxAlignment = State.Registers[2].singleton() ==
                            RegisterValue{RegisterValue::Kind::Constant, 8, 0};
  State.Nullable.reset();
  // Resolved runtime calls keep the one canonical memory-effect owner.
  if (Instruction.Call == CallKind::Syscall) {
    if (Options.AssumeNeverReturningSyscalls && Instruction.Syscall &&
        Instruction.Syscall->ReturnKind == SyscallReturnKind::Never)
      return false;

    if (Collect)
      Context.MayHaveUnwindowedInputWrite |=
          !Instruction.Syscall ||
          hasEffect(Instruction.Syscall->Effects, SyscallEffect::CPI);
    Context.HasMemoryTransfer |=
        Instruction.Syscall && (Instruction.Syscall->ID == Syscall::Memcpy ||
                                Instruction.Syscall->ID == Syscall::Memmove);
    const auto BeforeWrites = State.InputWrites;
    const auto CopySource = State.Origins[2].singleton();
    const auto CopyDestination = State.Origins[1].singleton();
    const auto CopyLength = State.Registers[3].singleton();
    if (!Instruction.Syscall) {
      Context.PreservesMemory = false;
      if (Collect) {
        Context.Effects.Unknown = true;
        Context.ReadEffects.Unknown = true;
      }
      if (Context.Generic)
        State.InputWrites.Unknown = true;
      State.InputSpills.clear();
    } else {
      for (const auto &Window : getSyscallMemory(Instruction.Syscall->ID)) {
        const bool Writes = Window.Access == SyscallMemoryAccess::Write;
        auto &Effects = Writes ? Context.Effects : Context.ReadEffects;
        if (Writes) {
          Context.PreservesMemory = false;
          State.InputSpills.clear();
        }
        std::optional<uint64_t> Bytes = Window.fixedBytes();
        if (!Bytes)
          if (const auto Length = Window.lengthArgument()) {
            const auto Value =
                State.Registers[argumentRegister(*Length)].singleton();
            if (Value.ValueKind == RegisterValue::Kind::Constant)
              Bytes = Value.Value;
          }
        if (!Bytes) {
          if (Collect)
            Effects.Unknown = true;
          if (Context.Generic && Writes)
            State.InputWrites.Unknown = true;
          continue;
        }
        const auto &Origins = State.Origins[argumentRegister(Window.Argument)];
        for (const auto &Address : possibleValues(Origins)) {
          if (!Writes && Address.ValueKind == RegisterValue::Kind::Constant &&
              Program.ExecutableImage.findRegion(Address.Value, *Bytes, true))
            continue;
          if (Collect)
            Effects.addWrite(Address, *Bytes, Program, CapturedAddresses.get());
          if (Context.Generic && Writes)
            State.InputWrites.addWrite(Address, *Bytes, Program,
                                       CapturedAddresses.get());
        }
      }
    }
    transfer(Instruction, State, nullptr);
    if (Context.Generic && Instruction.Syscall &&
        (Instruction.Syscall->ID == Syscall::Memcpy ||
         Instruction.Syscall->ID == Syscall::Memmove) &&
        CopyLength.ValueKind == RegisterValue::Kind::Constant)
      State.Postconditions.recordInputCopy(CopySource, CopyDestination,
                                           CopyLength.Value, BeforeWrites);
    return true;
  }
  const auto BeforeWrites = State.InputWrites;
  ContextCall Edge;
  Edge.CallerSummaryID = Context.ID;
  Edge.CallerSlot = Instruction.Slot;
  Edge.CalleeEntrySlot = Instruction.CallTarget;
  if (Instruction.Call == CallKind::Indirect) {
    const RegisterValue Target =
        State.Registers[Instruction.CallRegister].singleton();
    if (Target.ValueKind == RegisterValue::Kind::Constant) {
      Edge.CallXTargetAddress = Target.Value;
      Edge.CalleeEntrySlot = rawTargetSlot(Target.Value);
    }
  }
  Edge.LegacyRuntime = hasRegisteredLegacyRuntime(Instruction);

  const bool ExactHeapBump = Options.AssumeZeroHeapWord &&
                             !Edge.LegacyRuntime && Edge.CalleeEntrySlot &&
                             checkedHeapBumpAllocator(*Edge.CalleeEntrySlot);
  const auto EarlierPointerAllocations =
      ExactHeapBump && CompletedBefore && CompletedBefore->HeapBelowArray
          ? CompletedBefore->pointerBearingAllocations(State.Scratch.Values)
          : std::vector<std::pair<uint64_t, int64_t>>{};
  const auto CertifyHeapAllocation = [&] {
    if (ExactHeapBump && CompletedBefore && CompletedBefore->HeapBelowArray &&
        State.CompletedPrefix && State.CompletedPrefix->HeapBelowArray &&
        State.CompletedPrefix->ArraySource == CompletedBefore->ArraySource) {
      State.CompletedPrefix->HeapFence = CompletedBefore->HeapFence;
      State.CompletedPrefix->inheritAllocations(*CompletedBefore);
      if (ArrayRequest && ArrayRequest->Lower) {
        // An exact pre-call cursor is the latest successful downward bump.
        // Link the new result to it before the older heap fence so later
        // allocations can follow the full non-overlap chain.
        relateBumpToEarlierCursor(State.Scratch.Values, HeapCursorBefore,
                                  State.Registers[0], ArrayRequest->Lower);
        relateBumpToHeapFence(State.Scratch.Values, *CompletedBefore,
                              State.Registers[0], ArrayRequest->Lower);
      }
    }
    if (!ExactHeapBump || !CompletedBefore ||
        !CompletedBefore->HeapBelowArray || !ArrayRequest ||
        ArrayRequest->Lower == 0 || !State.CompletedPrefix ||
        !State.CompletedPrefix->HeapBelowArray ||
        State.CompletedPrefix->ArraySource != CompletedBefore->ArraySource ||
        State.Registers[0].unknown())
      return;
    std::vector<uint64_t> Captures;
    std::optional<int64_t> BaseOffset;
    bool MixedOffsets = false;
    for (const auto &Value : State.Registers[0].values()) {
      if (Value.ValueKind == RegisterValue::Kind::Constant && Value.Value == 0)
        continue;
      const auto Range = State.Scratch.Values.valueRange(Value);
      if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress || !Range ||
          Range->Lower == 0)
        continue;
      if (BaseOffset && *BaseOffset != Value.Offset) {
        MixedOffsets = true;
        break;
      }
      BaseOffset = Value.Offset;
      Captures.push_back(Value.Value);
    }
    llvm::sort(Captures);
    Captures.erase(std::unique(Captures.begin(), Captures.end()),
                   Captures.end());
    if (!MixedOffsets && !Captures.empty()) {
      State.CompletedPrefix->saveAllocation();
      State.CompletedPrefix->Allocation =
          CompletedArrayPrefix::AllocationBelowArray{
              std::move(Captures), *BaseOffset, ArrayRequest->Lower};
      for (uint64_t Capture : State.CompletedPrefix->Allocation->Captures)
        State.CompletedPrefix->rememberAllocationOrder(
            Capture, *BaseOffset, EarlierPointerAllocations);
    }
  };
  if (!Edge.CalleeEntrySlot)
    Edge.Barrier = CallXSummaryBarrier::UnknownTarget;
  else if (!ByEntry.contains(*Edge.CalleeEntrySlot) ||
           !Index.find(*Edge.CalleeEntrySlot))
    Edge.Barrier = CallXSummaryBarrier::UnsupportedRawEntry;
  else if (ActiveEntries.contains(*Edge.CalleeEntrySlot))
    Edge.Barrier = CallXSummaryBarrier::RecursiveCall;
  else if (ActiveEntries.size() >= Program.Config.MaxCallDepth - 1)
    Edge.Barrier = CallXSummaryBarrier::CallDepth;
  if ((Edge.Barrier == CallXSummaryBarrier::RecursiveCall ||
       Edge.Barrier == CallXSummaryBarrier::CallDepth) &&
      !Edge.LegacyRuntime &&
      !MayReturnFromBlock[ByEntry.at(*Edge.CalleeEntrySlot)]) {
    Edge.Barrier = CallXSummaryBarrier::NonReturningCall;
    if (Collect) {
      if (auto Error = retain(sizeof(Edge)))
        return std::move(Error);
      Context.RetainedBytes += sizeof(Edge);
      Context.Calls.push_back(Edge);
    }
    return false;
  }

  FunctionContext *Callee = nullptr;
  if (Edge.Barrier == CallXSummaryBarrier::None) {
    const size_t EntryBlock = ByEntry.at(*Edge.CalleeEntrySlot);
    // A literal CALLX may discover a block that was not a recognized function
    // root. Establish its generic summary before requesting a specialization.
    if (!Context.Generic && !GenericContexts.contains(EntryBlock) &&
        !SpecializationBudgetExhausted) {
      auto Generic = summarize(EntryBlock, ContextState{}, true);
      if (!Generic) {
        if (!SpecializationBudgetExhausted)
          return Generic.takeError();
        llvm::consumeError(Generic.takeError());
      }
    }
    const auto Generic = GenericContexts.find(EntryBlock);
    if (!Context.Generic &&
        (Generic == GenericContexts.end() || !Generic->second->Complete))
      Edge.Barrier = CallXSummaryBarrier::SummaryBudget;
  }
  if (Edge.Barrier == CallXSummaryBarrier::None) {
    ContextState Input = Context.Generic ? ContextState{} : State;
    if (Edge.LegacyRuntime) {
      // Legacy runtime dispatch precedes the function. Its effects cannot be
      // bypassed using the file-local target or the original arguments.
      Input.ValidatedInputBytesIntact = false;
      Input.ValidatedInputLayoutIntact = false;
      Input.ValidatedInputCountWordIntact = false;
      Input.ValidatedAccountCountSpills.clear();
      Input.CompletedPrefix.reset();
      Input.Scratch.clear();
      for (unsigned R = 0; R < callClobberedRegisterCount(Instruction.Call);
           ++R)
        Input.Registers[R] = {};
    }
    pushAbstractFrame(Input, Program);
    const size_t EntryBlock = ByEntry.at(*Edge.CalleeEntrySlot);
    CallXInputGeneralization Generalization = CallXInputGeneralization::None;
    auto Result = summarize(EntryBlock, Input, Context.Generic || ExactHeapBump,
                            &Generalization, &Edge.ReadProjectedInput);
    if (!Result) {
      if (Context.Generic || !SpecializationBudgetExhausted)
        return Result.takeError();
      llvm::consumeError(Result.takeError());
      Result = GenericContexts.at(EntryBlock);
      Generalization = CallXInputGeneralization::ResourceBudget;
    }
    Callee = *Result;
    if (!Edge.LegacyRuntime)
      Context.HasMemoryTransfer |= Callee->HasMemoryTransfer;
    Edge.CalleeSummaryID = Callee->ID;
    Edge.GeneralizedInputs = Callee->Generic;
    Edge.InputGeneralization = Generalization;
    if (Collect && !Callee->Sites.empty() && !Edge.LegacyRuntime &&
        !SpecializationBudgetExhausted) {
      uint64_t InputBytes = 0;
      if (Context.Generic) {
        InputBytes = sizeof(Input.Registers) +
                     State.Scratch.Values.retainedByteEstimate();
        for (const auto &Value : State.Registers)
          InputBytes += Value.allocatedBytes();
        if (auto Error = retain(InputBytes))
          return std::move(Error);
      }
      const auto ReleaseInput =
          llvm::scope_exit([&] { RetainedBytes -= InputBytes; });
      if (Context.Generic) {
        Input.Registers = State.Registers;
        Input.Scratch.Values = State.Scratch.Values;
        pushAbstractFrame(Input, Program);
      }
      if (auto Error = instantiateTargetInputs(Context, *Callee, Input, Edge)) {
        if (!SpecializationBudgetExhausted)
          return std::move(Error);
        llvm::consumeError(std::move(Error));
      }
    }
  }
  const bool ObservableCalleeReads =
      Callee && needsSummaryInputGuards(*Callee, Edge);

  const auto CertifyFreshArray = [&] {
    if (!FreshBoundedAllocation || !Callee || !Callee->Complete ||
        Edge.LegacyRuntime || !Edge.CalleeEntrySlot || !ExactHeapBump ||
        !State.ValidatedInputLayoutIntact ||
        !State.ValidatedInputCountWordIntact)
      return;
    std::optional<RegisterValue> Candidate;
    for (const auto &Value : State.Registers[0].values()) {
      if (Value.ValueKind == RegisterValue::Kind::Constant && !Value.Value)
        continue;
      if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress || Candidate)
        return;
      Candidate = Value;
    }
    if (!Candidate)
      return;
    constexpr uint64_t HeapTop = CheckedHeapTop;
    constexpr UnsignedValueRange Certified{HeapTop - MaxArrayRequest,
                                           HeapTop - 48};
    static_assert(Certified.Lower >= kHeapStart + sizeof(uint64_t));
    const auto Bounds = State.Scratch.Values.valueRange(*Candidate);
    if (!Bounds)
      return;
    const UnsignedValueRange Common{std::max(Bounds->Lower, Certified.Lower),
                                    std::min(Bounds->Upper, Certified.Upper)};
    if (Common.Lower > Common.Upper)
      return;
    // The authenticated bump helper starts at the heap top and its aligned
    // request fits above the first word. Its null branch cannot execute.
    State.Registers[0] = *Candidate;
    State.Origins[0] = *Candidate;
    State.Scratch.Values.writeValues(kHeapStart, *Candidate);
    State.Scratch.Values.refineCapturedRange(*Candidate, Common);
    State.CertifiedArrayAllocation = *Candidate;
  };
  const auto CertifyBoxStep = [&] {
    const bool Qualified =
        (FirstBoxRequest || SecondBoxRequest) && BoxAlignment && Callee &&
        Callee->Complete && !Edge.LegacyRuntime && Edge.CalleeEntrySlot &&
        ExactHeapBump && State.ValidatedInputLayoutIntact &&
        State.ValidatedInputCountWordIntact && State.CheckedIndex &&
        State.CheckedIndex->ArrayBase == CheckedIndexBefore->ArrayBase;
    if (!Qualified) {
      if (State.CheckedIndex && State.CheckedIndex->ArrayBase)
        State.CheckedIndex->clearPrefix();
      return;
    }
    std::optional<RegisterValue> Returned;
    for (const auto &Value : State.Registers[0].values()) {
      if (Value.ValueKind == RegisterValue::Kind::Constant && !Value.Value)
        continue;
      if (Value.ValueKind != RegisterValue::Kind::SymbolicAddress || Returned) {
        State.CheckedIndex->clearPrefix();
        return;
      }
      Returned = Value;
    }
    if (!Returned) {
      State.CheckedIndex->clearPrefix();
      return;
    }
    // With i<255 and A>=heap_top-48*255, even 255 original pairs leave
    // more than the first eight heap bytes. The matched helper therefore
    // takes its success branch; its aligned cursor is the return value.
    constexpr uint64_t HeapTop = CheckedHeapTop;
    constexpr uint64_t LowestBase = HeapTop - MaxArrayRequest;
    static_assert(LowestBase - 72 * (kMaxInstructionAccountCount - 1) - 72 >=
                  kHeapStart + sizeof(uint64_t));
    State.Registers[0] = *Returned;
    State.Origins[0] = *Returned;
    State.Scratch.Values.writeValues(kHeapStart, *Returned);
    const auto Narrow = [&](UnsignedValueRange Certified) {
      const auto Existing = State.Scratch.Values.valueRange(*Returned);
      if (!Existing)
        return false;
      Certified.Lower = std::max(Certified.Lower, Existing->Lower);
      Certified.Upper = std::min(Certified.Upper, Existing->Upper);
      if (Certified.Lower > Certified.Upper)
        return false;
      State.Scratch.Values.refineCapturedRange(*Returned, Certified);
      return true;
    };
    if (FirstBoxRequest) {
      if (!Narrow({LowestBase - 72 * (kMaxInstructionAccountCount - 1) - 32,
                   HeapTop - 33})) {
        State.CheckedIndex->clearPrefix();
        return;
      }
      State.Scratch.Values.refineCapturedDifference(
          *Returned, *State.CheckedIndex->ArrayBase,
          {uint64_t{0} - (72 * (kMaxInstructionAccountCount - 1) + 32),
           uint64_t{0} - 32});
      State.CheckedIndex->FreshFirst = *Returned;
      State.CheckedIndex->FreshSecond.reset();
      State.CheckedIndex->FreshFirstRegisters = registerBit(0);
      State.CheckedIndex->FreshSecondRegisters = 0;
      State.CheckedIndex->FreshFirstSpills.clear();
      State.CheckedIndex->FreshFirstCount = false;
      State.CheckedIndex->FreshSecondCount = false;
      State.CheckedIndex->FreshBoxFields = 0;
      State.CheckedIndex->HeapCursorStage = 32;
    } else {
      if (!Narrow({LowestBase - 72 * (kMaxInstructionAccountCount - 1) - 72,
                   HeapTop - 73})) {
        State.CheckedIndex->clearPrefix();
        return;
      }
      State.Scratch.Values.refineCapturedDifference(
          *Returned, *State.CheckedIndex->FreshFirst,
          {uint64_t{0} - 40, uint64_t{0} - 40});
      State.CheckedIndex->FreshSecond = *Returned;
      State.CheckedIndex->FreshSecondRegisters = registerBit(0);
      State.CheckedIndex->FreshSecondCount = false;
      State.CheckedIndex->FreshBoxFields = 0;
      State.CheckedIndex->HeapCursorStage = 72;
    }
  };

  const auto IncludeCalleeReads = [&] {
    if (!Collect || !ObservableCalleeReads || Edge.LegacyRuntime)
      return;
    auto Origins = State.Origins;
    pushAbstractFrame(Origins, Program);
    RegisterState EntryOrigins{};
    for (unsigned R = 0; R < kRegisterCount; ++R)
      EntryOrigins[R] = Origins[R].singleton();
    Context.ReadEffects.Unknown |= Callee->ReadEffects.Unknown;
    Context.ReadEffects.WritesFrames |= Callee->ReadEffects.WritesFrames;
    for (const auto &Read : Callee->ReadEffects.Writes) {
      const auto Address =
          substituteOrigin(Read.Address, EntryOrigins, Program);
      if (Address.ValueKind == RegisterValue::Kind::Constant &&
          Program.ExecutableImage.findRegion(Address.Value, Read.Size, true))
        continue;
      Context.ReadEffects.addWrite(Address, Read.Size, Program,
                                   CapturedAddresses.get());
    }
  };
  if (Callee && !Callee->Return) {
    IncludeCalleeReads();
    // Keep caller-conditioned sites reached before termination. Its writes
    // cannot affect a returning sibling path of this caller's summary.
    if (Collect) {
      if (auto Error = retain(sizeof(Edge)))
        return std::move(Error);
      Context.RetainedBytes += sizeof(Edge);
      Context.Calls.push_back(Edge);
      ++Callee->IncomingReferences;
    }
    return false;
  }
  const auto CopyLength = maximumCopyLength(State.Registers[3]);
  bool CopiesCapturedValue = false;
  bool CopiesKnownFrameRange = false;
  bool CopiesAddressOnly = false;
  bool UpdatesKnownDescriptor = false;
  // A leaf can implement the entire transfer with guest stores. A bounded
  // immutable source admits replay when its captured destination widens.
  if (Callee && !Callee->Generic && Callee->Effects.Unknown &&
      Callee->HasInlineStores && Callee->Calls.empty() && CopyLength &&
      *CopyLength &&
      State.Registers[1].singleton().ValueKind ==
          RegisterValue::Kind::SymbolicAddress) {
    const auto Source = State.Registers[2].singleton();
    CopiesCapturedValue =
        Source.ValueKind == RegisterValue::Kind::Constant &&
        Program.ExecutableImage.findRegion(Source.Value, *CopyLength, true);
  }
  // A specialized loop can also widen its destination to unknown. The
  // generic body identifies the transfer wrapper even when the specialized
  // path uses only inline stores and never reaches its copy syscall.
  if (Callee && (Callee->Generic || Callee->Effects.Unknown) && CopyLength &&
      GenericContexts.at(Callee->EntryBlock)->HasMemoryTransfer) {
    for (unsigned R : {1u, 2u})
      CopiesCapturedValue |= llvm::any_of(
          State.Registers[R].values(), [](const RegisterValue &Value) {
            return Value.ValueKind == RegisterValue::Kind::SymbolicAddress;
          });
    const auto Source = memoryAddress(State.Registers[2].singleton());
    const auto Destination = memoryAddress(State.Registers[1].singleton());
    // A bounded append can read and update a descriptor before returning.
    // Admit only a known holder; replay proves every branch and nested call.
    UpdatesKnownDescriptor =
        Callee->HasInlineStores && Destination &&
        State.Scratch.Values.readValues(*Destination).singleton().ValueKind ==
            RegisterValue::Kind::StackAddress;
    // An inline stack-copy loop can erase unrelated saved pointers when its
    // summary destination widens. Replay the known address/length path even
    // when the copied bytes are unknown. Plain syscall wrappers already have
    // transfer summaries; replaying those adds unrelated scratch snapshots to
    // later specializations and can displace their useful inputs.
    CopiesKnownFrameRange =
        Callee->HasInlineStores && Source && Destination &&
        Source->ValueKind == RegisterValue::Kind::StackAddress &&
        Destination->ValueKind == RegisterValue::Kind::StackAddress &&
        State.Scratch.Values.canModelRange(*Source, *CopyLength) &&
        State.Scratch.Values.canModelRange(*Destination, *CopyLength) &&
        (!State.Scratch.Values.empty() || !State.OriginScratch.Values.empty());
    const auto &DestinationOrigins = State.Origins[1];
    const bool FormalDestination = [&] {
      if (DestinationOrigins.unknown() || DestinationOrigins.values().empty())
        return false;
      const auto &First = DestinationOrigins.values().front();
      return First.ValueKind == RegisterValue::Kind::StackAddress &&
             First.Value >= 1 && First.Value <= kRegisterCount &&
             llvm::all_of(DestinationOrigins.values(), [&](const auto &Value) {
               return Value.ValueKind == First.ValueKind &&
                      Value.Value == First.Value;
             });
    }();
    // A transfer can have a precise write window even when its source bytes
    // are incomplete. The formal destination origin and a modeled source
    // address admit path replay, including multiple offsets of the same
    // formal parameter. The replay checks every branch and store. Only
    // effects, not a copied input-value claim, survive this path.
    CopiesAddressOnly =
        Callee->HasInlineStores && Source &&
        Source->ValueKind == RegisterValue::Kind::StackAddress &&
        State.Scratch.Values.canModelRange(*Source, *CopyLength) &&
        FormalDestination && State.Scratch.Values.empty() &&
        State.OriginScratch.Values.empty();
    if (Source && !CopiesCapturedValue)
      State.Scratch.Values.visitCells([&](const RegisterValue &Address,
                                          const ProvenValueSet &Value) {
        if (Address.ValueKind != Source->ValueKind ||
            Address.ValueKind == RegisterValue::Kind::SymbolicAddress)
          return;
        const uint64_t Offset = Address.Value - Source->Value;
        CopiesCapturedValue |=
            Offset < *CopyLength && sizeof(uint64_t) <= *CopyLength - Offset &&
            llvm::any_of(
                Value.values(),
                [](const RegisterValue &Stored) {
                  return Stored.ValueKind ==
                         RegisterValue::Kind::SymbolicAddress;
                });
      });
  }
  // A full specialization cache need not erase a known global-cell input.
  // Re-evaluate only an acyclic scalar path whose complete summary footprint
  // names fixed scratch cells. The path still proves every load, store, nested
  // return and branch using the actual caller state; no allocator identity,
  // fresh heap or no-alias assumption is inferred from a function's address.
  bool FixedMemory = false;
  if (!Context.Generic && Callee && Callee->Generic &&
      Edge.InputGeneralization ==
          CallXInputGeneralization::SpecializationLimit &&
      !Callee->HasMemoryTransfer && !Callee->ReadEffects.Unknown &&
      !Callee->ReadEffects.WritesFrames && !Callee->Effects.Unknown &&
      !Callee->Effects.WritesFrames && !Callee->ReadEffects.Writes.empty() &&
      !Callee->Effects.Writes.empty()) {
    const auto FixedCell = [](const MemoryWrite &Access) {
      return Access.Address.ValueKind == RegisterValue::Kind::Constant &&
             (Access.Size == 1 || Access.Size == 2 || Access.Size == 4 ||
              Access.Size == sizeof(uint64_t)) &&
             isScratchRange(Access.Address.Value, Access.Size);
    };
    const auto NumericInputs = [&](const ProvenValueSet &Values) {
      return !Values.unknown() &&
             llvm::all_of(Values.values(), [&](const RegisterValue &Value) {
               const auto Bounds =
                   unsignedValueRange(Value, CapturedAddresses.get());
               return Bounds && Bounds->Lower <= Bounds->Upper;
             });
    };
    FixedMemory =
        llvm::all_of(Callee->Effects.Writes, FixedCell) &&
        llvm::all_of(Callee->ReadEffects.Writes, [&](const MemoryWrite &Read) {
          const auto Values = State.Scratch.Values.readValues(
              Read.Address, static_cast<unsigned>(Read.Size));
          return FixedCell(Read) && (Values.unknown() || NumericInputs(Values));
        });
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if ((InputRegisters[Callee->EntryBlock] & registerBit(R)) &&
          !NumericInputs(State.Registers[R]))
        FixedMemory = false;
  }
  // An aggregate write envelope can lose the relation between a completed
  // array and later heap allocations. Revisit complete returning paths under
  // the actual checked caller state when the callee contains a memory
  // transfer or has an opaque or unwindowed effect.
  const bool NeedsPrefixReplay =
      Options.AssumeZeroHeapWord && Callee && Callee->Complete &&
      State.CompletedPrefix && !Edge.LegacyRuntime && !ExactHeapBump &&
      (Callee->Effects.Unknown || Callee->MayHaveUnwindowedInputWrite ||
       (Callee->Generic && !Callee->Effects.Writes.empty()) ||
       (Callee->HasMemoryTransfer && !Callee->Effects.Writes.empty()));

  // The completed callee transfer already covers every return. Budget this
  // optional refinement separately so callers can converge and publish sites.
  const bool CompletedPrefixReplay =
      NeedsPrefixReplay &&
      CheckedReplayInstructionVisits < kCallXContextCheckedReplayStartLimit;
  DeferredCheckedReplays += NeedsPrefixReplay && !CompletedPrefixReplay;

  if (CompletedPrefixReplay) {
    // A checked record word can outlive the full allocation extent. Give a
    // nested matched bump its proved older eight-byte extent before replay.
    State.CompletedPrefix->rememberMarkedRecordCells();
    CompletedBefore = State.CompletedPrefix;
  }

  FixedMemory |= CompletedPrefixReplay;
  // A bounded transfer loop uses the copy path's progressing-register proof.
  // The scalar path rejects all backedges, including a fully selected copy.
  const bool ReplayFixedMemory =
      FixedMemory && !(Callee && Callee->HasMemoryTransfer && CopyLength);
  if ((CopiesCapturedValue || CopiesKnownFrameRange || CopiesAddressOnly ||
       UpdatesKnownDescriptor || FixedMemory) &&
      !Edge.LegacyRuntime && !SpecializationBudgetExhausted) {
    const auto Bind = [&](RegisterValue Value) {
      return captureAddress(Context.ID, Instruction.Slot, Value.Value,
                            (*CapturedAddresses)[Value.Value]);
    };
    unsigned WatchWidth = 1;
    const bool CertifiedRecordResult =
        State.CompletedPrefix && State.CompletedPrefix->Iterator &&
        State.CompletedPrefix->Iterator->CurrentRecordRegisters;
    const bool CheckedHeapArray =
        State.CompletedPrefix && State.CompletedPrefix->HeapBelowArray &&
        State.CompletedPrefix->NonemptyOriginalCount &&
        State.CompletedPrefix->Cells
                .readValues(State.CompletedPrefix->ArraySource)
                .singleton() ==
            RegisterValue{RegisterValue::Kind::Constant, 1, 0} &&
        State.CompletedPrefix->Cells
                .readValues(State.CompletedPrefix->countCell())
                .singleton() ==
            RegisterValue{RegisterValue::Kind::Constant, 2, 0};
    auto Watch =
        State.CompletedPrefix
            ? immediatePostCallTag(Instruction, State,
                                   CertifiedRecordResult || CheckedHeapArray,
                                   WatchWidth)
            : std::nullopt;

    auto Copy =
        [&]() -> llvm::Expected<std::optional<MemoryPathInstantiation>> {
      const size_t Before = Visits;
      const auto Charge = llvm::scope_exit([&] {
        if (CompletedPrefixReplay)
          CheckedReplayInstructionVisits += Visits - Before;
      });
      auto Path = instantiateMemoryPath(Context, Callee->EntryBlock, State,
                                        ReplayFixedMemory, Bind,
                                        Instruction.Slot, Watch, WatchWidth);
      if (!Path || *Path || !CompletedPrefixReplay || !ReplayFixedMemory ||
          State.Scratch.Values.size() <
              3 * kMaxModeledScratchBytes / (4 * sizeof(uint64_t)))
        return Path;
      // A full scalar table can lose caller-owned words in a nested callee.
      // Retry the failed proof with the existing preference for older cells.
      return instantiateMemoryPath(Context, Callee->EntryBlock, State,
                                   ReplayFixedMemory, Bind, Instruction.Slot,
                                   Watch, WatchWidth, true);
    }();
    if (!Copy)
      return Copy.takeError();
    if (*Copy) {
      if (CopiesAddressOnly && !CopiesCapturedValue && !CopiesKnownFrameRange)
        (**Copy).Output.Postconditions.discardInputCopies();
      if (CompletedPrefixReplay && !(**Copy).Effects.Unknown) {
        const auto FrameTop =
            memoryAddress(State.Registers[kFramePointerRegister].singleton());
        const uint64_t FrameStride =
            automaticFrameStride(Program.Low.TheVersion, Program.Config);
        if (FrameTop) {
          const auto SavedOuterFramePointer = [&](const RegisterValue &Cell) {
            return savedOuterFramePointerCell(State.Scratch.Values, *FrameTop,
                                              FrameStride, Cell);
          };
          const auto SavedCallerImagePointer = [&](const RegisterValue &Cell) {
            if (FrameTop->ValueKind != RegisterValue::Kind::StackAddress ||
                Cell.ValueKind != RegisterValue::Kind::StackAddress ||
                FrameTop->Value < Program.Config.StackFrameSize ||
                Cell.Value < FrameTop->Value - Program.Config.StackFrameSize ||
                Cell.Value > FrameTop->Value - sizeof(uint64_t))
              return false;
            const auto Values = State.Scratch.Values.readValues(Cell);
            return !Values.unknown() && !Values.values().empty() &&
                   llvm::all_of(Values.values(), [&](RegisterValue Value) {
                     return Value.ValueKind == RegisterValue::Kind::Constant &&
                            Value.Offset == 0 &&
                            Program.ExecutableImage.findRegion(
                                Value.Value, sizeof(uint64_t), true);
                   });
          };
          const auto CallerRecordPointerCell = [&](const RegisterValue &Cell) {
            if (FrameTop->ValueKind != RegisterValue::Kind::StackAddress ||
                Cell.ValueKind != RegisterValue::Kind::StackAddress ||
                FrameTop->Value < Program.Config.StackFrameSize ||
                Cell.Value < FrameTop->Value - Program.Config.StackFrameSize ||
                Cell.Value > FrameTop->Value - sizeof(uint64_t))
              return false;
            const auto Pointer =
                State.Scratch.Values.readValues(Cell).singleton();
            if (Pointer.ValueKind != RegisterValue::Kind::SymbolicAddress)
              return false;
            const auto Record =
                memoryAddress(Pointer, kRecordPointerFieldOffset);
            return Record &&
                   isInitializedRecordMarker(
                       State.CompletedPrefix->Cells.readValues(*Record)
                           .singleton());
          };
          std::vector<std::pair<uint64_t, uint64_t>> SavedOlderFrames;
          State.Scratch.Values.visitScalarCells([&](const RegisterValue &Cell,
                                                    unsigned Width,
                                                    const ProvenValueSet &) {
            if (Width != sizeof(uint64_t) || !SavedOuterFramePointer(Cell))
              return;
            const auto Pointer = memoryAddress(
                State.Scratch.Values.readValues(Cell).singleton());
            if (!Pointer)
              return;
            const uint64_t Distance = FrameTop->Value - Pointer->Value;
            const uint64_t Frame = (Distance - 1) / FrameStride;
            const uint64_t Top = FrameTop->Value - Frame * FrameStride;
            if (Top < Program.Config.StackFrameSize ||
                Pointer->Value < Top - Program.Config.StackFrameSize ||
                Pointer->Value >= Top)
              return;
            const auto Bounds =
                std::pair{Top - Program.Config.StackFrameSize, Top};
            if (llvm::find(SavedOlderFrames, Bounds) == SavedOlderFrames.end())
              SavedOlderFrames.push_back(Bounds);
          });
          const auto SavedOlderFramePointerField =
              [&](const RegisterValue &Cell) {
                if (Cell.ValueKind != RegisterValue::Kind::StackAddress)
                  return false;
                const auto Value =
                    State.Scratch.Values.readValues(Cell).singleton();
                if (Value.ValueKind != RegisterValue::Kind::StackAddress &&
                    Value.ValueKind != RegisterValue::Kind::SymbolicAddress)
                  return false;
                return llvm::any_of(SavedOlderFrames, [&](const auto &Bounds) {
                  return Cell.Value >= Bounds.first &&
                         Cell.Value < Bounds.second &&
                         sizeof(uint64_t) <= Bounds.second - Cell.Value;
                });
              };
          const auto RestoreInputCell = [&](const RegisterValue &Cell) {
            const auto Marker =
                State.CompletedPrefix->Cells.readValues(Cell).singleton();
            const bool MarkedHeapRange =
                Cell.ValueKind == RegisterValue::Kind::StackAddress &&
                Marker.ValueKind == RegisterValue::Kind::Constant &&
                Marker.Value == 8 && Marker.Offset >= 0 &&
                isCheckedBoundedHeapRange(
                    State.Scratch.Values.readValues(Cell).singleton());
            return SavedOuterFramePointer(Cell) ||
                   SavedOlderFramePointerField(Cell) ||
                   SavedCallerImagePointer(Cell) ||
                   CallerRecordPointerCell(Cell) || MarkedHeapRange;
          };
          bool Missing = false;
          State.Scratch.Values.visitScalarCells([&](const RegisterValue &Cell,
                                                    unsigned Width,
                                                    const ProvenValueSet &) {
            Missing |= Width == sizeof(uint64_t) && RestoreInputCell(Cell) &&
                       (**Copy)
                           .Output.Scratch.Values.readValues(Cell, Width)
                           .unknown();
          });
          if (Missing) {
            ScratchState Surviving = State.Scratch;
            auto CalleeEntryRegisters = State.Registers;
            pushAbstractFrame(CalleeEntryRegisters, Program);
            (**Copy).Effects.invalidate(Surviving, CalleeEntryRegisters,
                                        Program);
            // Reimport caller-owned pointer words only when every aggregate
            // replay write proved the original cell untouched.
            (**Copy).Output.Scratch.Values.includeCells(Surviving.Values,
                                                        RestoreInputCell, true);
          }
        }
      }
      if (ReplayFixedMemory) {
        auto &Output = (**Copy).Output;
        const auto &Values = Output.Registers[kReturnRegister];
        std::optional<UnsignedValueRange> Bounds;
        bool Complete = !Values.unknown();
        bool HasNull = false, HasOtherResult = false, HasLiteralResult = false;
        std::optional<RegisterValue> ReturnedCapture;
        for (const auto &Value : Values.values()) {
          auto Range = Output.Scratch.Values.valueRange(Value);
          if (Output.Nullable &&
              (Output.Nullable->Registers & registerBit(kReturnRegister)) &&
              Output.Nullable->Value == Value && Output.Nullable->Bounds)
            Range = Output.Nullable->Bounds;
          if (!Range || Range->Lower > Range->Upper) {
            Complete = false;
            break;
          }
          if (Range->Lower == 0 && Range->Upper == 0) {
            HasNull = true;
            continue;
          }
          if (!hasHeapAddressLowerBound(Range->Lower)) {
            Complete = false;
            break;
          }
          HasLiteralResult |= Value.ValueKind == RegisterValue::Kind::Constant;
          if (Value.ValueKind == RegisterValue::Kind::SymbolicAddress &&
              (!ReturnedCapture || *ReturnedCapture == Value))
            ReturnedCapture = Value;
          else
            HasOtherResult = true;
          if (!Bounds)
            Bounds = *Range;
          else {
            Bounds->Lower = std::min(Bounds->Lower, Range->Lower);
            Bounds->Upper = std::max(Bounds->Upper, Range->Upper);
          }
        }
        // Keep an existing single identity, including its conditional fields,
        // and disjunctions containing only captured values. A literal/capture
        // mixture from complete paths still denotes one actual returned value.
        // Name that value without importing any alternative's private fields
        // or claiming freshness relative to an incoming captured pointer.
        if (ReturnedCapture &&
            ((HasOtherResult && !HasLiteralResult) ||
             (!HasOtherResult &&
              (!HasNull ||
               (Output.Nullable &&
                (Output.Nullable->Registers & registerBit(kReturnRegister)) &&
                Output.Nullable->Value == *ReturnedCapture &&
                Output.Nullable->ConditionalDefinition)))))
          Complete = false;
        if (Complete && Bounds) {
          // Name the one actual returned pointer after proving every input
          // case. Numeric bounds may widen, but this identity supplies neither
          // freshness nor correlation with other independently joined cells.
          auto Captured =
              captureAddress(Context.ID, Instruction.Slot, UINT64_MAX, *Bounds);
          if (!Captured)
            return Captured.takeError();
          // The caller's returned identity is conditional on non-null, even
          // when replay named the aligned temporary before its null guard.
          // Equal enclosures alone never equate independently returned values.
          const bool SameCapture = ReturnedCapture && !HasOtherResult;
          const bool New = !Output.definesCapture(Captured->Value);
          Output.Registers[kReturnRegister] = *Captured;
          if (HasNull) {
            Output.Registers[kReturnRegister].join(
                RegisterValue{RegisterValue::Kind::Constant, 0, 0});
            NullableCapture Facts{
                *Captured, registerBit(kReturnRegister), New, {}, {}};
            Facts.Bounds = Bounds;
            Facts.Values.setCoordinates(Coordinates);
            if (SameCapture && Output.Nullable &&
                (Output.Nullable->Registers & registerBit(kReturnRegister)) &&
                Output.Nullable->Value == *ReturnedCapture) {
              Facts.Values = std::move(Output.Nullable->Values);
              Facts.Postconditions = std::move(Output.Nullable->Postconditions);
            }
            // This equality is only available after the non-null selection.
            // Publishing it before that selection could expose conditional
            // fields through an older, unconditionally live alias.
            if (SameCapture)
              Facts.Values.refineCapturedDifference(*Captured, *ReturnedCapture,
                                                    {0, 0});
            Output.Nullable = std::move(Facts);
          }
          Output.Origins[kReturnRegister] = Output.Registers[kReturnRegister];
          Output.defineCapture(Captured->Value);
        }
      }
      Context.PreservesMemory = false;
      Edge.AppliedMemoryEffects = true;
      Edge.InstantiatedCopySlot = (**Copy).CopySlot;
      Edge.InstantiatedCopyBytes = (**Copy).CopySize;
      if ((**Copy).Stores || ReplayFixedMemory) {
        Edge.InstantiatedMemoryPathInstructions = (**Copy).Instructions;
        Edge.InstantiatedMemoryPathStores = (**Copy).Stores;
      }
      if (Collect) {
        Context.ReadEffects.include((**Copy).Reads, symbolicInputs(), Program);
        Context.Effects.include((**Copy).Effects, symbolicInputs(), Program);
        // A complete replay admits only guest calls and the modeled
        // memcpy/memmove syscalls. It has excluded every unwindowed CPI path
        // represented conservatively by the generic summary.
        Context.MayHaveUnwindowedInputWrite |= Edge.LegacyRuntime;
        if (auto Error = retain(sizeof(Edge)))
          return std::move(Error);
        Context.RetainedBytes += sizeof(Edge);
        Context.Calls.push_back(Edge);
        ++Callee->IncomingReferences;
      }
      ScratchState CallerCountSpills;
      CallerCountSpills.Values = std::move(State.ValidatedAccountCountSpills);
      if (ExactHeapBump)
        CallerCountSpills.Values.invalidate(kHeapStart, sizeof(uint64_t));
      else
        (**Copy).Effects.invalidate(CallerCountSpills, State.Registers,
                                    Program);
      auto CheckedIndexAfter = CheckedIndexBefore;
      if (CheckedIndexAfter)
        CheckedIndexAfter->afterCall(
            (**Copy).Effects, State.Registers, Program,
            callClobberedRegisterCount(Instruction.Call),
            ExactHeapBump && CheckedIndexBefore &&
                CheckedIndexBefore->ArrayBase.has_value());
      // A completed caller-bound replay has its own exact write footprint.
      // Retain the checked array relation only when that footprint preserves
      // the array and both source markers. The replayed scalar state alone
      // cannot certify those bytes after a nested call or memory copy.
      auto CompletedAfterReplay = CompletedBefore;
      if (CompletedPrefixReplay) {
        // This replay visited each returning instruction and applied its
        // exact stores to the caller state. The aggregate numeric write
        // envelope discards the allocation/array ordering proved there. Its
        // Unknown bit can describe a box write whose separation from the
        // array was checked by transferValues on every returning path.
        CompletedAfterReplay = (**Copy).Output.CompletedPrefix;
        if (!CompletedAfterReplay || !CompletedBefore ||
            CompletedAfterReplay->ArraySource != CompletedBefore->ArraySource ||
            Edge.LegacyRuntime ||
            CompletedAfterReplay->Cells
                    .readValues(CompletedAfterReplay->ArraySource)
                    .singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 1, 0} ||
            CompletedAfterReplay->Cells
                    .readValues(CompletedAfterReplay->countCell())
                    .singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 2, 0}) {
          CompletedAfterReplay.reset();
        } else {
          const uint16_t Clobbered =
              (uint16_t{1} << callClobberedRegisterCount(Instruction.Call)) - 1;
          CompletedAfterReplay->pruneIterator();
          CompletedAfterReplay->forgetRegisters(Clobbered);
          uint16_t Saved = 0;
          for (unsigned R = kFirstCalleeSavedRegister;
               R < kFramePointerRegister; ++R)
            if ((**Copy).Output.Registers[R] == State.Registers[R])
              Saved |= registerBit(R);
          CompletedAfterReplay->restoreUnchangedSavedRegisters(*CompletedBefore,
                                                               Saved);
          // A sole modeled copy inside the same certified allocation cannot
          // change its identity or the earlier allocation order. Other
          // replayed paths discard this path-local certificate.
          const bool RetainsAllocation =
              !(**Copy).Stores && (**Copy).CopySlot &&
              CompletedBefore->Allocation &&
              CompletedBefore->writeInsideCurrentAllocation(
                  State.Registers[1], 0, (**Copy).CopySize) &&
              CompletedAfterReplay->Allocation == CompletedBefore->Allocation &&
              CompletedAfterReplay->SavedAllocations ==
                  CompletedBefore->SavedAllocations;
          if (!RetainsAllocation) {
            // A checked allocation can escape through a complete pointer
            // word in the caller's frame. Keep only its proven extent and
            // order; callee-local allocations cannot justify later writes.
            std::vector<RegisterValue> EscapedCheckedPointers;
            const auto CallerTop = memoryAddress(
                State.Registers[kFramePointerRegister].singleton());
            if (CallerTop &&
                CallerTop->ValueKind == RegisterValue::Kind::StackAddress &&
                CallerTop->Value >= Program.Config.StackFrameSize)
              (**Copy).Output.Scratch.Values.visitScalarCells(
                  [&](const RegisterValue &Cell, unsigned Width,
                      const ProvenValueSet &Values) {
                    if (Width != sizeof(uint64_t) ||
                        Cell.ValueKind != RegisterValue::Kind::StackAddress ||
                        Values.unknown())
                      return;
                    const auto Address = memoryAddress(Cell);
                    if (!Address ||
                        Address->Value <
                            CallerTop->Value - Program.Config.StackFrameSize ||
                        Address->Value > CallerTop->Value - sizeof(uint64_t))
                      return;
                    for (const auto &Value : Values.values())
                      if (Value.ValueKind ==
                          RegisterValue::Kind::SymbolicAddress)
                        EscapedCheckedPointers.push_back(Value);
                  });
            llvm::sort(EscapedCheckedPointers, [](const RegisterValue &Left,
                                                  const RegisterValue &Right) {
              return std::tie(Left.Value, Left.Offset) <
                     std::tie(Right.Value, Right.Offset);
            });
            EscapedCheckedPointers.erase(
                std::unique(EscapedCheckedPointers.begin(),
                            EscapedCheckedPointers.end()),
                EscapedCheckedPointers.end());
            std::vector<CompletedArrayPrefix::SavedAllocation> Inherited;
            for (auto Saved : CompletedAfterReplay->SavedAllocations) {
              if (!CompletedAfterReplay->HeapBelowArray)
                break;
              std::optional<uint64_t> EarlierBytes;
              if (CompletedBefore->Allocation &&
                  Saved.BaseOffset == CompletedBefore->Allocation->BaseOffset &&
                  std::binary_search(
                      CompletedBefore->Allocation->Captures.begin(),
                      CompletedBefore->Allocation->Captures.end(),
                      Saved.Capture))
                EarlierBytes = CompletedBefore->Allocation->MinimumBytes;
              else if (const auto *Earlier =
                           CompletedBefore->findSavedAllocation(
                               Saved.Capture, Saved.BaseOffset))
                EarlierBytes = Earlier->MinimumBytes;
              if (!EarlierBytes) {
                const bool Escaped = llvm::any_of(
                    EscapedCheckedPointers, [&](const RegisterValue &Pointer) {
                      if (Pointer.Value != Saved.Capture ||
                          Saved.MinimumBytes < kBoundedAllocationBytes)
                        return false;
                      const WideInt Position =
                          static_cast<WideInt>(Pointer.Offset) -
                          Saved.BaseOffset;
                      return Position >= 0 &&
                             static_cast<WideUInt>(Position) <=
                                 Saved.MinimumBytes - kBoundedAllocationBytes;
                    });
                if (!Escaped)
                  continue;
              } else {
                Saved.MinimumBytes =
                    std::min(Saved.MinimumBytes, *EarlierBytes);
              }
              Inherited.push_back(Saved);
            }
            CompletedAfterReplay->Allocation.reset();
            CompletedAfterReplay->SavedAllocations = std::move(Inherited);
            CompletedAfterReplay->pruneAllocationOrders();
          }
        }
      } else if (CompletedAfterReplay) {
        if ((**Copy).Effects.Unknown || Edge.LegacyRuntime ||
            Callee->MayHaveUnwindowedInputWrite) {
          CompletedAfterReplay.reset();
        } else {
          for (const auto &Write : (**Copy).Effects.Writes) {
            // A replay can still describe a write through an entry formal.
            // Its raw address is not a concrete caller address and cannot be
            // compared with A until that formal is rebound.
            if (Write.Address.ValueKind == RegisterValue::Kind::StackAddress &&
                Write.Address.Value >= 1 &&
                Write.Address.Value <= kRegisterCount) {
              CompletedAfterReplay.reset();
              break;
            }
            const ProvenValueSet Address(Write.Address);
            if (CompletedAfterReplay->HeapBelowArray && !ExactHeapBump &&
                mayWriteWindow(Address, 0, Write.Size, State.Scratch.Values,
                               kHeapStart, kHeapStart + sizeof(uint64_t))) {
              CompletedAfterReplay->HeapBelowArray = false;
              CompletedAfterReplay->HeapFence.reset();
            }
            if (CompletedAfterReplay->BoxFields &&
                mayWriteCheckedBoxFields(Address, 0, Write.Size,
                                         State.Scratch.Values))
              CompletedAfterReplay->BoxFields = 0;
            if (mayWriteHeapRegion(Address, 0, Write.Size,
                                   State.Scratch.Values) &&
                mayWriteCompletedAccountArray(
                    Address, 0, Write.Size,
                    State.Scratch.Values.readValues(
                        CompletedAfterReplay->ArraySource),
                    State.Scratch.Values.readValues(
                        CompletedAfterReplay->countCell()),
                    State.Scratch.Values)) {
              CompletedAfterReplay.reset();
              break;
            }
          }
          if (CompletedAfterReplay) {
            ScratchState Markers;
            Markers.Values = std::move(CompletedAfterReplay->Cells);
            (**Copy).Effects.invalidate(Markers, State.Registers, Program);
            CompletedAfterReplay->Cells = std::move(Markers.Values);
            if (CompletedAfterReplay->Cells
                        .readValues(CompletedAfterReplay->ArraySource)
                        .singleton() !=
                    RegisterValue{RegisterValue::Kind::Constant, 1, 0} ||
                CompletedAfterReplay->Cells
                        .readValues(CompletedAfterReplay->countCell())
                        .singleton() !=
                    RegisterValue{RegisterValue::Kind::Constant, 2, 0}) {
              CompletedAfterReplay.reset();
            } else {
              const uint16_t Clobbered =
                  (uint16_t{1}
                   << callClobberedRegisterCount(Instruction.Call)) -
                  1;
              CompletedAfterReplay->pruneIterator();
              CompletedAfterReplay->forgetRegisters(Clobbered);
            }
          }
        }
      }
      State = std::move((**Copy).Output);
      State.CompletedPrefix = std::move(CompletedAfterReplay);

      CertifyHeapAllocation();
      State.ValidatedAccountCountSpills = std::move(CallerCountSpills.Values);
      if (Edge.LegacyRuntime)
        State.ValidatedInputBytesIntact = false;
      if (Edge.LegacyRuntime)
        State.ValidatedInputLayoutIntact = false;
      if (Edge.LegacyRuntime)
        State.ValidatedInputCountWordIntact = false;
      // Every returning replay path has applied its stores to this state.
      // Keep only the caller's entry fact, surviving count spills and
      // callee-saved count carriers; callee-local loads are not caller facts.
      State.ValidatedInputHasAccount =
          State.ValidatedInputCountWordIntact && InputHasAccountBefore;
      State.ValidatedInputEmpty = State.ValidatedInputLayoutIntact &&
                                  State.ValidatedInputCountWordIntact &&
                                  InputEmptyBefore;
      State.ValidatedAccountCountCarriers =
          State.ValidatedInputCountWordIntact
              ? AccountCountCarriersBefore &
                    ~((uint16_t{1}
                       << callClobberedRegisterCount(Instruction.Call)) -
                      1)
              : 0;
      if (!State.ValidatedInputCountWordIntact)
        State.ValidatedAccountCountSpills.clear();
      State.CheckedIndex =
          State.ValidatedInputCountWordIntact && State.ValidatedInputHasAccount
              ? std::move(CheckedIndexAfter)
              : CheckedCursor{};
      if (State.CheckedIndex && !State.ValidatedInputLayoutIntact) {
        State.CheckedIndex->clearCursor();
        State.CheckedIndex->clearPrefix();
      }
      CertifyFreshArray();
      CertifyBoxStep();
      if (!Context.Generic)
        State.Postconditions.discardInputCopies();
      return true;
    }
  }
  IncludeCalleeReads();
  Context.PreservesMemory &=
      Callee && Callee->PreservesMemory && !Edge.LegacyRuntime;
  auto OriginEntry = State.Origins;
  pushAbstractFrame(OriginEntry, Program);
  RegisterState ScalarOriginEntry{};
  for (unsigned R = 0; R < kRegisterCount; ++R)
    ScalarOriginEntry[R] = OriginEntry[R].singleton();
  ContextState ValueEntry;
  ValueEntry.Registers = State.Registers;
  pushAbstractFrame(ValueEntry, Program);
  auto CompletedAfter = CompletedBefore;

  if (CompletedAfter) {
    if (!Callee || !Callee->Complete || Edge.LegacyRuntime ||
        Callee->Effects.Unknown || Callee->MayHaveUnwindowedInputWrite) {
      CompletedAfter.reset();
    } else {
      for (const auto &Write : Callee->Effects.Writes) {
        const bool Formal =
            Write.Address.ValueKind == RegisterValue::Kind::StackAddress &&
            Write.Address.Value >= 1 && Write.Address.Value <= kRegisterCount;
        const auto Actual =
            Formal ? substituteOrigins(ProvenValueSet(Write.Address),
                                       ValueEntry.Registers, Program)
                   : ProvenValueSet(Write.Address);

        if (CompletedAfter->HeapBelowArray && !ExactHeapBump &&
            mayWriteWindow(Actual, 0, Write.Size, State.Scratch.Values,
                           kHeapStart, kHeapStart + sizeof(uint64_t))) {
          CompletedAfter->HeapBelowArray = false;
          CompletedAfter->HeapFence.reset();
        }
        if (CompletedAfter->BoxFields &&
            mayWriteCheckedBoxFields(Actual, 0, Write.Size,
                                     State.Scratch.Values))
          CompletedAfter->BoxFields = 0;
        // The exact checked bump writes only the heap cursor word. The
        // completed array's heap fence places that word below every record,
        // even when generic scalar widening has forgotten the array count.
        const bool CheckedCursorWrite =
            ExactHeapBump && CompletedAfter->HeapBelowArray && !Formal &&
            Write.Address.ValueKind == RegisterValue::Kind::Constant &&
            Write.Address.Value == kHeapStart && Write.Address.Offset == 0 &&
            Write.Size == sizeof(uint64_t);
        if (!CheckedCursorWrite &&
            mayWriteHeapRegion(Actual, 0, Write.Size, State.Scratch.Values) &&
            mayWriteCompletedAccountArray(
                Actual, 0, Write.Size,
                State.Scratch.Values.readValues(CompletedAfter->ArraySource),
                State.Scratch.Values.readValues(CompletedAfter->countCell()),
                State.Scratch.Values)) {
          CompletedAfter.reset();
          break;
        }
      }
      if (CompletedAfter) {
        ScratchState Markers;
        Markers.Values = std::move(CompletedAfter->Cells);
        Callee->Effects.invalidate(Markers, ValueEntry.Registers, Program);
        CompletedAfter->Cells = std::move(Markers.Values);
        if (CompletedAfter->Cells.readValues(CompletedAfter->ArraySource)
                    .singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 1, 0} ||
            CompletedAfter->Cells.readValues(CompletedAfter->countCell())
                    .singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 2, 0}) {
          CompletedAfter.reset();
        } else {
          const uint16_t Clobbered =
              (uint16_t{1} << callClobberedRegisterCount(Instruction.Call)) - 1;
          CompletedAfter->pruneIterator();
          CompletedAfter->forgetRegisters(Clobbered);
        }
      }
    }
  }

  bool InputBytesIntactAfter = InputBytesIntactBefore && Callee &&
                               Callee->Complete && !Edge.LegacyRuntime &&
                               !Callee->Effects.Unknown &&
                               !Callee->MayHaveUnwindowedInputWrite;
  bool InputLayoutIntactAfter = InputLayoutIntactBefore && Callee &&
                                Callee->Complete && !Edge.LegacyRuntime &&
                                !Callee->Effects.Unknown &&
                                !Callee->MayHaveUnwindowedInputWrite;
  bool CountWordIntactAfter = CountWordIntactBefore && Callee &&
                              Callee->Complete && !Edge.LegacyRuntime &&
                              !Callee->Effects.Unknown &&
                              !Callee->MayHaveUnwindowedInputWrite;
  if (Collect)
    Context.MayHaveUnwindowedInputWrite |=
        !Callee || Edge.LegacyRuntime || Callee->MayHaveUnwindowedInputWrite;
  if (InputBytesIntactAfter || InputLayoutIntactAfter || CountWordIntactAfter)
    for (const auto &Write : Callee->Effects.Writes) {
      const bool Formal =
          Write.Address.ValueKind == RegisterValue::Kind::StackAddress &&
          Write.Address.Value >= 1 && Write.Address.Value <= kRegisterCount;
      const auto Actual = Formal
                              ? substituteOrigins(ProvenValueSet(Write.Address),
                                                  ValueEntry.Registers, Program)
                              : ProvenValueSet(Write.Address);
      if (InputBytesIntactAfter &&
          mayWriteInputRegion(Actual, 0, Write.Size, State.Scratch.Values))
        InputBytesIntactAfter = false;
      if (InputLayoutIntactAfter &&
          mayWriteInputRegion(Actual, 0, Write.Size, State.Scratch.Values))
        InputLayoutIntactAfter = false;
      if (CountWordIntactAfter &&
          mayWriteInputCountWord(Actual, 0, Write.Size, State.Scratch.Values))
        CountWordIntactAfter = false;
      if (!InputBytesIntactAfter && !InputLayoutIntactAfter &&
          !CountWordIntactAfter)
        break;
    }
  std::optional<int64_t> ReturnFrameDelta = int64_t{0};
  if (Callee && Callee->Return) {
    const auto Formal =
        Callee->Input.Registers[kFramePointerRegister].singleton();
    const auto Actual = ValueEntry.Registers[kFramePointerRegister].singleton();
    if (Formal.ValueKind == RegisterValue::Kind::StackAddress) {
      int64_t Delta;
      if (Actual.ValueKind != RegisterValue::Kind::StackAddress ||
          Actual.Value != Formal.Value ||
          llvm::SubOverflow(Actual.Offset, Formal.Offset, Delta))
        ReturnFrameDelta.reset();
      else
        ReturnFrameDelta = Delta;
    }
  }
  // A complete specialized return may prove that the original descriptor
  // survived even when its aggregate numeric write envelope overlaps A.
  // Import only the returned must-fact, dropping caller-only copied markers.
  if (CompletedBefore && Callee && Callee->Return &&
      Callee->Return->CompletedPrefix && Callee->Input.CompletedPrefix &&
      !Callee->Generic && !Edge.LegacyRuntime &&
      Edge.InputGeneralization == CallXInputGeneralization::None &&
      ReturnFrameDelta) {
    auto ReturnedComplete = *Callee->Return->CompletedPrefix;
    bool UnboundCalleeCell = false;
    ReturnedComplete.Cells.visitCells(
        [&](const RegisterValue &Address, const ProvenValueSet &Value) {
          const auto NewlyDefined = [&](const RegisterValue &Part) {
            return Part.ValueKind == RegisterValue::Kind::SymbolicAddress &&
                   CaptureDefinitions[Part.Value].Owner == Callee->ID;
          };
          UnboundCalleeCell |= NewlyDefined(Address) ||
                               llvm::any_of(Value.values(), NewlyDefined);
        });
    // Incoming captures have the caller's identity in this exact
    // specialization. Only captures made by the callee need rebinding before
    // their returned cells can be imported into the caller's coordinates.
    if (!UnboundCalleeCell &&
        ReturnedComplete.Cells.translateFrameCoordinates(*ReturnFrameDelta)) {
      const auto Array =
          translateFrameValues(ReturnedComplete.ArraySource, ReturnFrameDelta)
              .singleton();
      const auto Count = memoryAddress(Array, sizeof(uint64_t));
      const RegisterValue ArrayMarker{RegisterValue::Kind::Constant, 1, 0};
      const RegisterValue CountMarker{RegisterValue::Kind::Constant, 2, 0};
      if (Array == CompletedBefore->ArraySource && Count &&
          ReturnedComplete.Cells.readValues(Array).singleton() == ArrayMarker &&
          ReturnedComplete.Cells.readValues(*Count).singleton() ==
              CountMarker) {
        ReturnedComplete.ArraySource = Array;
        ReturnedComplete.pruneIterator();
        // r6..r9 and r10 resume with their caller values. Callee-local
        // roles on these registers do not describe the restored values.
        ReturnedComplete.forgetRegisters(AllRegisters);
        ReturnedComplete.HeapFence.reset();
        if (CompletedAfter) {
          ReturnedComplete.HeapFence = CompletedAfter->HeapBelowArray
                                           ? CompletedAfter->HeapFence
                                           : std::nullopt;
          ReturnedComplete.HeapBelowArray |= CompletedAfter->HeapBelowArray;
          ReturnedComplete.ArrayRegisters = CompletedAfter->ArrayRegisters;
          ReturnedComplete.CountRegisters = CompletedAfter->CountRegisters;
          ReturnedComplete.NextRecordRegisters =
              CompletedAfter->NextRecordRegisters;
          ReturnedComplete.FirstBoxRegisters =
              CompletedAfter->FirstBoxRegisters;
          ReturnedComplete.FirstBoxTailRegisters =
              CompletedAfter->FirstBoxTailRegisters;
          ReturnedComplete.SecondBoxRegisters =
              CompletedAfter->SecondBoxRegisters;
          ReturnedComplete.SecondBoxBorrowRegisters =
              CompletedAfter->SecondBoxBorrowRegisters;
          ReturnedComplete.BoundedAllocationRegisters =
              CompletedAfter->BoundedAllocationRegisters;
          ReturnedComplete.BoundedBelowSavedRegisters =
              CompletedAfter->BoundedBelowSavedRegisters;
          ReturnedComplete.BoundedBelowSavedCapture =
              CompletedAfter->BoundedBelowSavedCapture;
          if (ReturnedComplete.Iterator && CompletedAfter->Iterator &&
              ReturnedComplete.Iterator->CursorOffset ==
                  CompletedAfter->Iterator->CursorOffset)
            ReturnedComplete.Iterator = CompletedAfter->Iterator;
        } else if (CompletedBefore->HeapBelowArray &&
                   ReturnedComplete.HeapBelowArray &&
                   !CompletedBefore->NonemptyArrayBases.empty() &&
                   ReturnedComplete.NonemptyArrayBases ==
                       CompletedBefore->NonemptyArrayBases) {
          // A call cannot change r6..r9's addresses. If its returned prefix
          // proves the same array but its aggregate write envelope discarded
          // the caller prefix, those registers still name the original parser
          // boxes. Restore only their spatial roles; record contents and the
          // iterator must come from the callee's returning paths.
          uint16_t Saved = 0;
          for (unsigned R = kFirstCalleeSavedRegister;
               R < kFramePointerRegister; ++R)
            Saved |= registerBit(R);
          ReturnedComplete.FirstBoxRegisters =
              CompletedBefore->FirstBoxRegisters & Saved;
          ReturnedComplete.FirstBoxTailRegisters =
              CompletedBefore->FirstBoxTailRegisters & Saved;
          ReturnedComplete.SecondBoxRegisters =
              CompletedBefore->SecondBoxRegisters & Saved;
          ReturnedComplete.SecondBoxBorrowRegisters =
              CompletedBefore->SecondBoxBorrowRegisters & Saved;
        }
        CompletedAfter = std::move(ReturnedComplete);
      }
    }
  }
  ProvenValueSet ReturnOrigins;
  llvm::Error CaptureError = llvm::Error::success();
  std::set<size_t> ImportedCaptures;
  std::optional<bool> NullableWasNew;
  std::map<uint64_t, uint64_t> NewCaptures;
  uint64_t NewCaptureBytes = 0;
  const auto ReleaseNewCaptures =
      llvm::scope_exit([&] { RetainedBytes -= NewCaptureBytes; });
  const auto BindCapture = [&](RegisterValue Value) {
    if (Edge.LegacyRuntime || !Callee ||
        CaptureDefinitions[Value.Value].Owner != Callee->ID)
      return Value;
    auto Bound = captureAddress(Context.ID, Instruction.Slot, Value.Value,
                                (*CapturedAddresses)[Value.Value]);
    if (!Bound) {
      CaptureError =
          llvm::joinErrors(std::move(CaptureError), Bound.takeError());
      return RegisterValue{};
    }
    ImportedCaptures.insert(Bound->Value);
    if (Callee->Return && Callee->Return->Nullable &&
        Value.Value == Callee->Return->Nullable->Value.Value && !NullableWasNew)
      NullableWasNew = !State.definesCapture(Bound->Value);
    if (Callee->TaggedReturn && !State.definesCapture(Bound->Value)) {
      constexpr uint64_t Bytes =
          sizeof(decltype(NewCaptures)::value_type) + 4 * sizeof(void *);
      if (auto Error = retain(Bytes)) {
        CaptureError =
            llvm::joinErrors(std::move(CaptureError), std::move(Error));
        return RegisterValue{};
      }
      NewCaptureBytes += Bytes;
      NewCaptures.emplace(Value.Value, Bound->Value);
    }
    State.defineCapture(Bound->Value);
    Bound->Offset = Value.Offset;
    return *Bound;
  };
  MemoryPostconditions ReturnedPostconditions;
  if (Callee && Callee->Return && !Edge.LegacyRuntime) {
    ReturnedPostconditions = Callee->Return->Postconditions;
    ReturnedPostconditions.transformSymbols(BindCapture);
  }
  if (Callee && Callee->Return && !Edge.LegacyRuntime)
    ReturnOrigins = substituteOrigins(
        mapSymbolicValues(Callee->Return->Origins[0], BindCapture), OriginEntry,
        Program);
  if (CaptureError)
    return std::move(CaptureError);
  std::optional<NullableCapture> ReturnedNullable;
  uint64_t ReturnedNullableBytes = 0;
  const auto ReleaseReturnedNullable =
      llvm::scope_exit([&] { RetainedBytes -= ReturnedNullableBytes; });
  if (Callee && Callee->Return && Callee->Return->Nullable &&
      (Callee->Return->Nullable->Registers & registerBit(0)) &&
      !Edge.LegacyRuntime) {
    const auto &Template = *Callee->Return->Nullable;
    const auto Capture = BindCapture(Template.Value);
    if (CaptureError)
      return std::move(CaptureError);
    MemoryPostconditions Fields = Template.Postconditions;
    Fields.transformSymbols(BindCapture);
    if (CaptureError)
      return std::move(CaptureError);
    ScratchState Values;
    Values.Values.setCoordinates(Coordinates);
    Fields.apply(Values, ValueEntry.Registers, Program, &State.Scratch);
    auto Objects = Template.Values;
    rebaseReturnedFrame(Objects, ReturnFrameDelta);
    if (Callee->Generic &&
        Edge.InputGeneralization !=
            CallXInputGeneralization::EquivalentGenericInputs)
      Objects.discardFrameCoordinates();
    Objects.transformSymbols(BindCapture);
    if (CaptureError)
      return std::move(CaptureError);
    Values.Values.includeCells(Objects, [](const auto &) { return true; });
    Values.Values.refineCapturedRanges(Template.Values, BindCapture);
    ReturnedNullable = NullableCapture{Capture,
                                       registerBit(0),
                                       Template.ConditionalDefinition &&
                                           NullableWasNew.value_or(false),
                                       std::move(Values.Values),
                                       {}};
    ReturnedNullable->Bounds = Template.Bounds;
    ReturnedNullable->Postconditions.include(Fields, OriginEntry, Program);
    ReturnedNullableBytes = ReturnedNullable->retainedByteEstimate() +
                            Fields.retainedByteEstimate() +
                            Objects.retainedByteEstimate();
    if (auto Error = retain(ReturnedNullableBytes)) {
      ReturnedNullableBytes = 0;
      return std::move(Error);
    }
  }
  if (CaptureError)
    return std::move(CaptureError);
  std::optional<TaggedMemory> ReturnedTagged;
  uint64_t ReturnedTaggedBytes = 0;
  const auto ReleaseReturnedTagged =
      llvm::scope_exit([&] { RetainedBytes -= ReturnedTaggedBytes; });
  if (Callee && Callee->TaggedReturn && !Edge.LegacyRuntime) {
    const auto &Template = *Callee->TaggedReturn;
    const auto Address = memoryAddress(
        substituteOrigins(mapSymbolicValues(Template.Address, BindCapture),
                          ValueEntry.Registers, Program)
            .singleton());
    StoredRegisterMemory Owner;
    Owner.setCoordinates(Coordinates);
    if (Address && Owner.canModelRange(*Address, Template.Width)) {
      ReturnedTagged = TaggedMemory{*Address, Template.Width, 0, {}, {}};
      for (const auto &Original : Template.Cases) {
        MemoryPostconditions Fields = Original.Postconditions;
        Fields.transformSymbols(BindCapture);
        ScratchState Values;
        Values.Values.setCoordinates(Coordinates);
        Fields.apply(Values, ValueEntry.Registers, Program, &State.Scratch);
        auto Applied =
            applyStoredExpressions(Fields, ValueEntry, State.Scratch, Values);
        if (!Applied)
          return Applied.takeError();
        auto Objects = Original.Values;
        rebaseReturnedFrame(Objects, ReturnFrameDelta);
        Objects.transformSymbols(BindCapture);
        // Projected reuse can change unread incoming globals. Only rebound
        // postconditions and owned captures survive that weaker binding;
        // an absolute snapshot could restore a previous invocation's value.
        Values.Values.includeCells(Objects, [&](const RegisterValue &Cell) {
          return !Edge.ReadProjectedInput ||
                 Cell.ValueKind == RegisterValue::Kind::SymbolicAddress;
        });
        // These constraints describe the selected returning case. Bind their
        // immutable values just like its payload, rather than dropping them
        // during the general cell transformation above.
        Values.Values.refineCapturedRanges(Original.Values, BindCapture);
        const uint64_t Temporary = Fields.retainedByteEstimate() +
                                   Values.retainedByteEstimate() +
                                   Objects.retainedByteEstimate();
        if (auto Error = retain(Temporary))
          return std::move(Error);
        const auto Release =
            llvm::scope_exit([&] { RetainedBytes -= Temporary; });
        const auto Tag = Values.Values.readValues(*Address, Template.Width);
        if (Tag != Original.Tags) {
          ReturnedTagged.reset();
          break;
        }
        TaggedMemoryCase Case;
        Case.Tags = Original.Tags;
        Case.Values = std::move(Values.Values);
        if (CompletedBefore && Original.BorrowArraySource) {
          const auto Source =
              translateFrameValues(
                  mapSymbolicValues(ProvenValueSet(*Original.BorrowArraySource),
                                    BindCapture),
                  ReturnFrameDelta)
                  .singleton();
          if (Source == CompletedBefore->ArraySource) {
            auto BorrowCells = Original.BorrowCells;
            rebaseReturnedFrame(BorrowCells, ReturnFrameDelta);
            BorrowCells.transformSymbols(BindCapture);
            Case.BorrowArraySource = Source;
            Case.BorrowCells = std::move(BorrowCells);
          }
        }
        std::vector<std::pair<RegisterValue, size_t>> Composed;
        const uint64_t ComposedBytes =
            Context.Generic && Fields.expressionCount()
                ? Fields.size() * sizeof(decltype(Composed)::value_type)
                : 0;
        if (auto Error = retain(ComposedBytes))
          return std::move(Error);
        const auto ReleaseComposed =
            llvm::scope_exit([&] { RetainedBytes -= ComposedBytes; });
        if (ComposedBytes)
          if (auto Error = composeStoredExpressions(Fields, State, OriginEntry,
                                                    Composed))
            return std::move(Error);
        // Consume callee IDs against the actual call entry above; only
        // explicitly rebound expressions can survive in the formal lane.
        // Selecting the tag later restores the already captured payload,
        // including when this call changed its original source cell.
        Fields.discardExpressions();
        for (const auto &[Address, Expression] : Composed)
          Fields.storeExpression(Address, Expression);
        Case.Postconditions.include(Fields, OriginEntry, Program);
        ReturnedTagged->Cases.push_back(std::move(Case));
        const uint64_t Bytes = ReturnedTagged->retainedByteEstimate();
        if (auto Error = retain(Bytes - ReturnedTaggedBytes))
          return std::move(Error);
        ReturnedTaggedBytes = Bytes;
      }
      if (ReturnedTagged)
        Edge.InstantiatedTaggedOutputCases = ReturnedTagged->Cases.size();
    }
  }
  if (CaptureError)
    return std::move(CaptureError);
  std::optional<size_t> ReturnExpression;
  const bool NeedsReturnExpression = LiveCallReturns[Instruction.Slot];
  ProvenValueSet InstantiatedReturn;
  if (Callee && Callee->Generic && Callee->Return && !Edge.LegacyRuntime &&
      NeedsReturnExpression &&
      Callee->Return->InputExpressions[kReturnRegister] &&
      substituteOrigins(Callee->Return->Origins[kReturnRegister],
                        ValueEntry.Registers, Program)
          .unknown()) {
    const size_t Expression =
        *Callee->Return->InputExpressions[kReturnRegister];
    if (inputExpressionBound(Expression, ValueEntry)) {
      // A loaded return describes the callee's entry memory. Consume it before
      // applying writes, including writes that alias its already captured load.
      const uint64_t Bytes = inputEvaluationBytes(Expression);
      if (auto Error = retain(Bytes))
        return std::move(Error);
      const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
      std::vector<CallXInputExpressionValue> Proof;
      auto Value =
          evaluateInputExpression(Expression, ValueEntry, State.Scratch, Proof);
      if (!Value)
        return Value.takeError();
      InstantiatedReturn = std::move(*Value);
      Edge.InstantiatedReturnInputExpression = !InstantiatedReturn.unknown();
      if (Collect && Edge.InstantiatedReturnInputExpression)
        ++InstantiatedReturnInputExpressions;
    }
  }
  if (Context.Generic && Callee && Callee->Return && !Edge.LegacyRuntime &&
      NeedsReturnExpression && ReturnOrigins.unknown() &&
      Callee->Return->InputExpressions[kReturnRegister]) {
    // Complete substituted origins already describe this return. Rebuilding
    // their instruction chain repeats work at every solver replay and can
    // consume the fixed budget before unrelated caller proofs are reached.
    auto Expression = composeReturnExpression(
        *Callee->Return->InputExpressions[kReturnRegister], State, OriginEntry);
    if (!Expression)
      return Expression.takeError();
    ReturnExpression = *Expression;
  }
  std::vector<std::pair<RegisterValue, size_t>> ComposedFields;
  uint64_t ComposedBytes = 0;
  const auto ReleaseComposed =
      llvm::scope_exit([&] { RetainedBytes -= ComposedBytes; });
  if (Context.Generic && Callee && Callee->Return && !Edge.LegacyRuntime) {
    ComposedBytes = ReturnedPostconditions.size() *
                    sizeof(decltype(ComposedFields)::value_type);
    if (auto Error = retain(ComposedBytes)) {
      ComposedBytes = 0;
      return std::move(Error);
    }
    if (auto Error = composeStoredExpressions(ReturnedPostconditions, State,
                                              OriginEntry, ComposedFields))
      return std::move(Error);
  }
  if (Collect) {
    if (!Callee || Edge.LegacyRuntime) {
      Context.Effects.Unknown = true;
      Context.ReadEffects.Unknown = true;
    } else {
      Context.Effects.include(Callee->Effects, ScalarOriginEntry, Program,
                              CapturedAddresses.get());
    }
  }
  // This is the canonical caller ABI: r0-r5 are clobbered, r6-r10 survive.
  // A converged callee supplies only its return carrier and memory effects.
  ScratchState Preserved;
  ScratchState PreservedOrigins = State.OriginScratch;
  const bool PreserveInput =
      Callee && Callee->PreservesMemory && !Edge.LegacyRuntime;
  if (Context.Generic && !PreserveInput) {
    if (Callee && !Edge.LegacyRuntime)
      State.InputWrites.include(Callee->Effects, ScalarOriginEntry, Program,
                                CapturedAddresses.get());
    else
      State.InputWrites.Unknown = true;
  }
  const bool EquivalentLeaf = Edge.InputGeneralization ==
                              CallXInputGeneralization::EquivalentGenericInputs;
  const bool ApplyEffects =
      Callee &&
      ((Callee->Generic && !EquivalentLeaf) || Edge.ReadProjectedInput) &&
      !Callee->Effects.Unknown && !Edge.LegacyRuntime;
  ScratchState PreservedRecordPointers;
  uint64_t PreservedRecordPointerBytes = 0;
  const auto ReleaseRecordPointers =
      llvm::scope_exit([&] { RetainedBytes -= PreservedRecordPointerBytes; });
  if (!PreserveInput && !ApplyEffects && Callee && Callee->Return &&
      !Callee->Effects.Unknown && !Callee->MayHaveUnwindowedInputWrite &&
      !Edge.LegacyRuntime && CompletedBefore) {
    // The specialized return projects unread caller words away. Retain
    // checked stack pointer words when the complete callee effects prove them
    // untouched. A live later-record marker selects symbolic identities; a
    // bounded-allocation marker also selects a numeric heap interval without
    // inventing an identity for its unknown concrete address.
    std::vector<uint64_t> RecordBearingCaptures;
    CompletedBefore->Cells.visitCells(
        [&](const RegisterValue &Cell, const ProvenValueSet &Value) {
          if (Cell.ValueKind == RegisterValue::Kind::SymbolicAddress &&
              isLaterRecordMarker(Value.singleton()))
            RecordBearingCaptures.push_back(Cell.Value);
        });
    llvm::sort(RecordBearingCaptures);
    RecordBearingCaptures.erase(
        std::unique(RecordBearingCaptures.begin(), RecordBearingCaptures.end()),
        RecordBearingCaptures.end());
    PreservedRecordPointers.Values.setCoordinates(Coordinates);
    CompletedBefore->Cells.visitCells([&](const RegisterValue &Cell,
                                          const ProvenValueSet &Value) {
      const auto Marker = Value.singleton();
      if (Cell.ValueKind != RegisterValue::Kind::StackAddress ||
          Cell.Value <= kRegisterCount ||
          Marker.ValueKind != RegisterValue::Kind::Constant ||
          Marker.Value != 8 || Marker.Offset < 0)
        return;
      const auto Pointer = State.Scratch.Values.readValues(Cell).singleton();
      const bool LiveRecord =
          Pointer.ValueKind == RegisterValue::Kind::SymbolicAddress &&
          std::binary_search(RecordBearingCaptures.begin(),
                             RecordBearingCaptures.end(), Pointer.Value);
      const bool CheckedHeapRange = isCheckedBoundedHeapRange(Pointer);
      if (LiveRecord || CheckedHeapRange)
        PreservedRecordPointers.Values.writeValues(Cell, Pointer);
    });
    if (!PreservedRecordPointers.Values.empty()) {
      Callee->Effects.invalidate(PreservedRecordPointers, ValueEntry.Registers,
                                 Program);
      PreservedRecordPointerBytes =
          PreservedRecordPointers.retainedByteEstimate();
      if (auto Error = retain(PreservedRecordPointerBytes)) {
        PreservedRecordPointerBytes = 0;
        return std::move(Error);
      }
    }
  }
  if (PreserveInput || ApplyEffects)
    Preserved = State.Scratch;
  else if (Callee && !Edge.LegacyRuntime) {
    // These cells were projected out of the callee input. Keep the caller's
    // current facts only where the callee's complete may-writes cannot touch.
    Preserved.Values = State.Scratch.Values;
    Preserved.Values.discardWordCells();
    Callee->Effects.invalidate(Preserved, ValueEntry.Registers, Program);
  }
  if (!PreserveInput && ApplyEffects) {
    Edge.AppliedMemoryEffects = true;
    Edge.PreservedOlderFrames =
        Callee->Effects.invalidate(Preserved, ValueEntry.Registers, Program) &&
        Callee->Effects.WritesFrames;
  }
  if (!PreserveInput) {
    ScratchState CountSpills;
    CountSpills.Values = std::move(State.ValidatedAccountCountSpills);
    if (Callee && ExactHeapBump)
      CountSpills.Values.invalidate(kHeapStart, sizeof(uint64_t));
    else if (Callee && !Edge.LegacyRuntime)
      Callee->Effects.invalidate(CountSpills, ValueEntry.Registers, Program);
    else
      CountSpills.clear();
    State.ValidatedAccountCountSpills = std::move(CountSpills.Values);
    ScratchState NonzeroSpills;
    NonzeroSpills.Values = std::move(State.NonzeroSpills);
    if (Callee && !Edge.LegacyRuntime)
      Callee->Effects.invalidate(NonzeroSpills, ValueEntry.Registers, Program);
    else
      NonzeroSpills.clear();
    State.NonzeroSpills = std::move(NonzeroSpills.Values);
    ScratchState Spills;
    Spills.Values = std::move(State.InputSpills);
    if (Callee && !Edge.LegacyRuntime)
      Callee->Effects.invalidate(Spills, ValueEntry.Registers, Program);
    else
      Spills.clear();
    State.InputSpills = std::move(Spills.Values);
    if (Callee && !Edge.LegacyRuntime)
      Callee->Effects.invalidate(PreservedOrigins, ValueEntry.Registers,
                                 Program);
    else
      PreservedOrigins.clear();
  }
  MemoryPostconditions PreservedPostconditions = State.Postconditions;
  ScratchState ReturnScratch;
  if (Callee && Callee->Return) {
    ReturnScratch = PreserveInput || ApplyEffects ? std::move(Preserved)
                    : Edge.ReadProjectedInput     ? ScratchState{}
                                                  : Callee->Return->Scratch;
    if (!PreserveInput && !ApplyEffects) {
      rebaseReturnedFrame(ReturnScratch.Values, ReturnFrameDelta);
      ReturnScratch.Values.transformSymbols(BindCapture);
      // Exact input binding permits the same immutable-value constraints as
      // the returned cells. A general symbol transformation alone drops them.
      if (!Edge.ReadProjectedInput)
        ReturnScratch.Values.refineCapturedRanges(
            Callee->Return->Scratch.Values, BindCapture);
      ReturnScratch.Values.includeCells(
          PreservedRecordPointers.Values,
          [](const RegisterValue &) { return true; }, true);
      ReturnScratch.Values.includeCells(
          Preserved.Values, [](const RegisterValue &) { return true; });
    }
    if (Callee->Generic && !EquivalentLeaf && !PreserveInput && !ApplyEffects) {
      // Generic frame coordinates are a private symbolic anchor. Only
      // explicitly substituted postconditions can restore caller-frame cells.
      ReturnScratch.Memory.clear();
      ReturnScratch.Values.discardFrameCoordinates();
    }
    if (!Edge.LegacyRuntime) {
      // Locally defined returned objects keep their proven bounds even when
      // caller memory is preserved or projected. Incoming aliases still need
      // the exact-input binding above; no caller fact is imported here.
      ReturnScratch.Values.refineCapturedRanges(
          Callee->Return->Scratch.Values, [&](RegisterValue Value) {
            const auto Bound = BindCapture(Value);
            return Bound.ValueKind == RegisterValue::Kind::SymbolicAddress &&
                           ImportedCaptures.contains(Bound.Value)
                       ? Bound
                       : RegisterValue{};
          });
      PreservedPostconditions.invalidate(Callee->Effects, ScalarOriginEntry,
                                         Program);
      Edge.AppliedStoredValues = ReturnedPostconditions.apply(
          ReturnScratch, ValueEntry.Registers, Program, &State.Scratch);
      auto Stored = applyStoredExpressions(ReturnedPostconditions, ValueEntry,
                                           State.Scratch, ReturnScratch);
      if (!Stored)
        return Stored.takeError();
      Edge.AppliedStoredValues += *Stored;
      if (Collect)
        InstantiatedStoredValueInputExpressions += *Stored;
      // IDs belong to the callee's entry. Consume them against its actual
      // entry snapshot, then keep only explicitly composed caller IDs.
      ReturnedPostconditions.discardExpressions();
      for (const auto &[Address, Expression] : ComposedFields)
        ReturnedPostconditions.storeExpression(Address, Expression, &Program,
                                               CapturedAddresses.get());
      // Only generic mode tracks the complete entry-relative write history.
      // A specialized caller can consume this copy against its current memory,
      // but must not later replay it against its own earlier entry snapshot.
      if (!Context.Generic)
        ReturnedPostconditions.discardInputCopies();
      PreservedPostconditions.include(ReturnedPostconditions, OriginEntry,
                                      Program, &BeforeWrites,
                                      CapturedAddresses.get());
    } else {
      PreservedPostconditions.clear();
    }
  } else {
    PreservedPostconditions.clear();
  }
  if (Callee && Callee->Return && !Edge.LegacyRuntime) {
    auto OwnedObjects = Callee->Return->Scratch.Values;
    rebaseReturnedFrame(OwnedObjects, ReturnFrameDelta);
    OwnedObjects.transformSymbols(BindCapture);
    ReturnScratch.Values.includeCells(
        OwnedObjects, [&](const RegisterValue &Address) {
          return Address.ValueKind == RegisterValue::Kind::SymbolicAddress &&
                 ImportedCaptures.contains(Address.Value);
        });
  }
  if (CaptureError)
    return std::move(CaptureError);
  if (Collect) {
    if (auto Error = retain(sizeof(Edge)))
      return std::move(Error);
    Context.RetainedBytes += sizeof(Edge);
    Context.Calls.push_back(Edge);
    if (Edge.CalleeSummaryID)
      ++Callee->IncomingReferences;
  }
  auto CountSpillsAfter = std::move(State.ValidatedAccountCountSpills);
  auto CheckedIndexAfter = CheckedIndexBefore;
  if (CheckedIndexAfter && Callee && !Edge.LegacyRuntime)
    CheckedIndexAfter->afterCall(Callee->Effects, ValueEntry.Registers, Program,
                                 callClobberedRegisterCount(Instruction.Call),
                                 ExactHeapBump && CheckedIndexBefore &&
                                     CheckedIndexBefore->ArrayBase.has_value());
  else
    CheckedIndexAfter.reset();
  transfer(Instruction, State, nullptr);
  State.CompletedPrefix = std::move(CompletedAfter);
  State.ValidatedInputBytesIntact = InputBytesIntactAfter;
  State.ValidatedInputLayoutIntact = InputLayoutIntactAfter;
  State.ValidatedInputCountWordIntact = CountWordIntactAfter;
  State.ValidatedInputHasAccount =
      CountWordIntactAfter && InputHasAccountBefore;
  State.ValidatedInputEmpty =
      InputLayoutIntactAfter && CountWordIntactAfter && InputEmptyBefore;
  State.ValidatedAccountCountCarriers =
      CountWordIntactAfter
          ? AccountCountCarriersBefore &
                ~((uint16_t{1}
                   << callClobberedRegisterCount(Instruction.Call)) -
                  1)
          : 0;
  if (CountWordIntactAfter)
    State.ValidatedAccountCountSpills = std::move(CountSpillsAfter);
  State.CheckedIndex = CountWordIntactAfter && InputHasAccountBefore
                           ? std::move(CheckedIndexAfter)
                           : CheckedCursor{};
  if (State.CheckedIndex && !InputLayoutIntactAfter) {
    State.CheckedIndex->clearCursor();
    State.CheckedIndex->clearPrefix();
  }
  if (Callee) {
    State.Registers[0] =
        translateFrameValues(Callee->Return->Registers[0], ReturnFrameDelta);
    State.Scratch = std::move(ReturnScratch);
    State.Scratch.Memory.clear();
    if (Callee->Complete && !Edge.LegacyRuntime && !Edge.ReadProjectedInput &&
        Callee->CompletedArrayOutput) {
      const auto Output =
          translateFrameValues(ProvenValueSet(*Callee->CompletedArrayOutput),
                               ReturnFrameDelta)
              .singleton();
      const auto ArrayCell = memoryAddress(Output, 16);
      const auto CountCell = memoryAddress(Output, 24);
      if (ArrayCell && CountCell) {
        CompletedArrayPrefix Complete;
        Complete.BoxFields = Callee->Return->CompletedPrefix->BoxFields;
        Complete.KeyPointerFields =
            Callee->Return->CompletedPrefix->KeyPointerFields;
        Complete.BooleanFields = Callee->Return->CompletedPrefix->BooleanFields;
        Complete.HeapBelowArray =
            Callee->Return->CompletedPrefix->HeapBelowArray;
        Complete.Cells.setCoordinates(Coordinates);
        Complete.ArraySource = *ArrayCell;
        for (uint64_t Capture :
             Callee->Return->CompletedPrefix->NonemptyArrayBases) {
          const auto Bound =
              BindCapture({RegisterValue::Kind::SymbolicAddress, Capture, 0});
          if (Bound.ValueKind == RegisterValue::Kind::SymbolicAddress &&
              Bound.Offset == 0)
            Complete.NonemptyArrayBases.push_back(Bound.Value);
        }
        llvm::sort(Complete.NonemptyArrayBases);
        Complete.NonemptyArrayBases.erase(
            std::unique(Complete.NonemptyArrayBases.begin(),
                        Complete.NonemptyArrayBases.end()),
            Complete.NonemptyArrayBases.end());
        Complete.Cells.writeValues(
            *ArrayCell, RegisterValue{RegisterValue::Kind::Constant, 1, 0});
        Complete.Cells.writeValues(
            *CountCell, RegisterValue{RegisterValue::Kind::Constant, 2, 0});
        State.CompletedPrefix = std::move(Complete);
      }
    }
    if (Callee->Generic && !EquivalentLeaf) {
      const auto Instantiated =
          Edge.LegacyRuntime ? ProvenValueSet{}
                             : substituteOrigins(Callee->Return->Origins[0],
                                                 ValueEntry.Registers, Program);
      if (!Instantiated.unknown())
        State.Registers[0] = Instantiated;
      else
        for (const auto &Value : State.Registers[0].values())
          if (Value.ValueKind == RegisterValue::Kind::StackAddress) {
            State.Registers[0] = {};
            break;
          }
    }
    if (!InstantiatedReturn.unknown())
      State.Registers[kReturnRegister] = std::move(InstantiatedReturn);
    State.Registers[0] = mapSymbolicValues(State.Registers[0], BindCapture);
    std::optional<ProvenValueSet> CapturedReturn;
    std::optional<uint64_t> NewCapture;
    for (auto Value : State.Registers[0].values()) {
      if (NeedsReturnExpression &&
          Value.ValueKind == RegisterValue::Kind::UnsignedRange &&
          hasHeapAddressLowerBound(Value.Value)) {
        auto Captured = captureAddress(Context.ID, Instruction.Slot, UINT64_MAX,
                                       *unsignedValueRange(Value));
        if (!Captured)
          return Captured.takeError();
        Value = *Captured;
        const auto Bounds = (*CapturedAddresses)[Value.Value];
        if (!State.definesCapture(Value.Value) && Bounds.Lower != 0 &&
            Bounds.Lower <= Bounds.Upper)
          NewCapture = Value.Value;
        State.defineCapture(Value.Value);
      }
      if (!CapturedReturn)
        CapturedReturn = Value;
      else
        CapturedReturn->join(Value);
    }
    if (CapturedReturn && !Edge.LegacyRuntime)
      State.Registers[0] = *CapturedReturn;
    const auto IsNullableReturn = [&](const RegisterValue &Capture) {
      return State.Registers[0].values().size() == 2 &&
             llvm::all_of(State.Registers[0].values(), [&](const auto &Value) {
               return (Value.ValueKind == RegisterValue::Kind::Constant &&
                       Value.Value == 0) ||
                      Value == Capture;
             });
    };
    if (NewCapture && !Edge.LegacyRuntime) {
      const RegisterValue Value{RegisterValue::Kind::SymbolicAddress,
                                *NewCapture, 0};
      if (IsNullableReturn(Value))
        State.Nullable = NullableCapture{Value, registerBit(0), true, {}, {}};
    }
    if (ReturnedNullable && IsNullableReturn(ReturnedNullable->Value))
      State.Nullable = std::move(ReturnedNullable);
    if (CaptureError)
      return std::move(CaptureError);
    if (ReturnedTagged) {
      // Binding other return lanes can introduce additional escaping names.
      // Complete the per-case history after all bindings, without creating
      // names for private objects that never escaped the callee.
      for (const auto &[Source, Bound] : NewCaptures) {
        ReturnedTagged->ConditionalCaptures.push_back(Bound);
        for (size_t I = 0; I < ReturnedTagged->Cases.size(); ++I) {
          const auto &Definitions =
              Callee->TaggedReturn->Cases[I].DefinedCaptures;
          if (std::binary_search(Definitions.begin(), Definitions.end(),
                                 Source))
            ReturnedTagged->Cases[I].DefinedCaptures.push_back(Bound);
        }
      }
      llvm::sort(ReturnedTagged->ConditionalCaptures);
      for (auto &Case : ReturnedTagged->Cases)
        llvm::sort(Case.DefinedCaptures);
      const uint64_t Bytes = ReturnedTagged->retainedByteEstimate();
      if (auto Error = retain(Bytes - ReturnedTaggedBytes))
        return std::move(Error);
      ReturnedTaggedBytes = Bytes;
    }
    if (!State.Registers[0].unknown() &&
        llvm::all_of(State.Registers[0].values(),
                     [](const RegisterValue &Value) {
                       return Value.ValueKind ==
                                  RegisterValue::Kind::Constant ||
                              Value.ValueKind ==
                                  RegisterValue::Kind::SymbolicAddress;
                     }) &&
        llvm::any_of(
            State.Registers[0].values(), [](const RegisterValue &Value) {
              return Value.ValueKind == RegisterValue::Kind::SymbolicAddress;
            }))
      ReturnOrigins = State.Registers[0];
    State.Origins[0] = ReturnOrigins;
    State.OriginScratch = std::move(PreservedOrigins);
    State.OriginScratch.Memory.clear();
    State.Postconditions = std::move(PreservedPostconditions);
    State.Tagged = std::move(ReturnedTagged);
  }
  if (Context.Generic) {
    for (unsigned R = 0; R < callClobberedRegisterCount(Instruction.Call); ++R)
      State.InputExpressions[R].reset();
    if (NeedsReturnExpression && !ReturnExpression && !Edge.LegacyRuntime) {
      auto Expression = inputOriginExpression(State.Origins[kReturnRegister]);
      if (!Expression)
        return Expression.takeError();
      ReturnExpression = *Expression;
    }
    State.InputExpressions[kReturnRegister] = ReturnExpression;
  }
  // The generic summary binds the callee's return capture only above. A
  // checked allocation cannot be certified from the clobbered pre-return r0.
  CertifyHeapAllocation();

  CertifyFreshArray();
  CertifyBoxStep();
  return true;
}

llvm::Expected<std::optional<size_t>>
ContextFlow::restoredEntryWord(const MedInstruction &Store,
                               const MedBlock &Block,
                               const ContextState &State) {
  if (Store.Op != Operation::Store || Store.Width != kDoubleWordBitWidth ||
      !State.InputExpressions[Store.Dst] || State.InputWrites.Unknown ||
      State.InputWrites.WritesFrames || !State.InputWrites.Writes.empty())
    return std::optional<size_t>{};
  uint16_t Saved = 0;
  for (unsigned R = 0; R < kRegisterCount; ++R) {
    if (!State.InputExpressions[R])
      continue;
    const auto &Value = InputExpressions[*State.InputExpressions[R]];
    if (Value.Kind != CallXInputExpressionKind::Instruction ||
        Value.Input != State.InputExpressions[Store.Dst])
      continue;
    const auto *Load = Index.find(Value.InstructionSlot);
    if (Load->Op != Operation::Load ||
        Load->Semantics.MemoryWidth != kDoubleWordBitWidth ||
        Load->Offset != Store.Offset)
      continue;
    if (Value.MemoryGuard) {
      const auto &Guard = InputMemoryGuards[*Value.MemoryGuard];
      if (Guard.Unknown || Guard.WritesFrames || !Guard.Writes.empty())
        continue;
    }
    Saved |= registerBit(R);
  }
  if (!Saved)
    return std::optional<size_t>{};
  // The saved entry word and its address survive until the next store in this
  // block. Calls, other stores, changed addresses and narrow restores cannot
  // establish that the caller sees its original bytes again on return.
  for (size_t Slot = Store.Slot + Store.SlotWidth; Slot < Block.EndSlot;
       ++Slot) {
    const auto *Instruction = Index.find(Slot);
    if (!Instruction)
      continue;
    if (auto Error = visit())
      return std::move(Error);
    if (Instruction->Call != CallKind::None)
      return std::optional<size_t>{};
    if (Instruction->Op == Operation::Store) {
      if (Instruction->Form == OperandForm::StoreReg &&
          Instruction->Width == kDoubleWordBitWidth &&
          Instruction->Dst == Store.Dst &&
          Instruction->Offset == Store.Offset &&
          (Saved & registerBit(Instruction->Src)))
        return std::optional<size_t>{Slot};
      return std::optional<size_t>{};
    }
    if (Instruction->Semantics.WritesDestination) {
      if (Instruction->Dst == Store.Dst)
        return std::optional<size_t>{};
      Saved &= ~registerBit(Instruction->Dst);
      if (!Saved)
        return std::optional<size_t>{};
    }
  }
  return std::optional<size_t>{};
}

llvm::Expected<bool> ContextFlow::replay(FunctionContext &Context,
                                         size_t BlockID, ContextState &State,
                                         uint16_t &Defined, bool Collect) {
  const MedBlock &Block = Program.Med.Blocks[BlockID];
  struct ShiftedOrigin {
    size_t Slot;
    unsigned Register;
    uint64_t Amount;
    RegisterValue Origin;
  };
  // An adjacent inverse shift pair in this block can preserve an origin when
  // the left shift loses no bits. Keep only this local transfer witness; an
  // alternate block entry or intervening instruction cannot inherit it.
  std::optional<ShiftedOrigin> PreviousShift;
  std::optional<size_t> RestoringStore;
  MissingRegisters Missing;
  if (Collect)
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if (State.Registers[R].unknown()) {
        Missing[R].Kind = BlockID == Context.EntryBlock
                              ? CallXMissingFactKind::IncomingRegister
                              : CallXMissingFactKind::BlockEntry;
        Missing[R].InputRegister = R;
        if (BlockID != Context.EntryBlock)
          Missing[R].Slot = Block.StartSlot;
      }
  for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
    const MedInstruction *Instruction = Index.find(Slot);
    if (!Instruction)
      continue;
    if (auto Error = visit())
      return std::move(Error);
    refineOrigins(Context, State);
    const auto Shift = std::exchange(PreviousShift, std::nullopt);
    std::optional<RegisterValue> RestoredOrigin;
    if (Instruction->Width == kDoubleWordBitWidth &&
        Instruction->Form == OperandForm::DstImm &&
        (Instruction->Op == Operation::LSh ||
         Instruction->Op == Operation::RSh)) {
      const uint64_t Amount = normalizeImmediate(
          Instruction->Immediate, Instruction->Semantics.Immediate);
      if (Instruction->Op == Operation::RSh && Shift &&
          Shift->Slot + 1 == Slot && Shift->Register == Instruction->Dst &&
          Shift->Amount == Amount)
        RestoredOrigin = Shift->Origin;
      if (Instruction->Op == Operation::LSh) {
        const auto Origin = State.Origins[Instruction->Dst].singleton();
        const auto &Values = State.Registers[Instruction->Dst];
        // The owning instruction validator bounds immediate shifts to 0..63.
        if (hasValueIdentity(Origin) && !Values.unknown() &&
            llvm::all_of(Values.values(), [&](const RegisterValue &Value) {
              const auto Bounds =
                  unsignedValueRange(Value, CapturedAddresses.get());
              return Bounds && Bounds->Upper <= (UINT64_MAX >> Amount);
            }))
          PreviousShift = ShiftedOrigin{Slot, Instruction->Dst, Amount, Origin};
      }
    }
    if (Collect && Instruction->Op == Operation::CallX &&
        Instruction->Call == CallKind::Indirect) {
      auto Site = evidence(Context, *Instruction, State, Missing,
                           BlockID != Context.EntryBlock);
      if (Context.Generic && !Site.InputExpression &&
          Site.Result == CallXContextResult::UnknownTarget) {
        auto Expression =
            inputOriginExpression(State.Origins[Instruction->CallRegister]);
        if (!Expression)
          return Expression.takeError();
        Site.InputExpression = *Expression;
      }
      const uint64_t Bytes =
          sizeof(Site) + Site.TargetValueAlternatives.allocatedBytes();
      if (auto Error = retain(Bytes))
        return std::move(Error);
      Context.RetainedBytes += Bytes;
      Context.Sites.push_back(std::move(Site));
    }
    if (Instruction->Call != CallKind::None) {
      const size_t FirstEdge = Context.Calls.size();
      auto Continues = call(Context, *Instruction, State, Collect);
      if (!Continues)
        return Continues.takeError();
      CallInputs Callee;
      uint16_t ObservableRegisters = AllRegisters;
      if (Collect) {
        Callee = {0, false};
        ObservableRegisters = 0;
        for (size_t I = FirstEdge; I < Context.Calls.size(); ++I) {
          const auto &Edge = Context.Calls[I];
          if (Edge.Barrier != CallXSummaryBarrier::None || Edge.LegacyRuntime) {
            Callee = {};
            ObservableRegisters = AllRegisters;
            break;
          }
          const auto &Summary = *Contexts[*Edge.CalleeSummaryID];
          Callee.Registers |= usedCalleeInputs(
              *Instruction, Summary.EntryBlock,
              Summary.Generic ? InputRegisters[Summary.EntryBlock]
                              : Summary.ReuseInputRegisters);
          Callee.Memory |= Summary.Generic ? ReadsMemory[Summary.EntryBlock]
                                           : Summary.ReuseReadsMemory;
          if (needsSummaryInputGuards(Summary, Edge))
            ObservableRegisters |= usedCalleeInputs(
                *Instruction, Summary.EntryBlock,
                Summary.Generic ? InputRegisters[Summary.EntryBlock]
                                : Summary.ObservableInputRegisters);
        }
      }
      const auto Dependencies = instructionDependencies(*Instruction, Callee);
      if (Collect) {
        Context.ReuseInputRegisters |= Dependencies.Reads & ~Defined;
        Context.ObservableInputRegisters |=
            instructionDependencies(*Instruction, {ObservableRegisters, false})
                .Reads &
            ~Defined;
        Context.ReuseReadsMemory |= Dependencies.Memory;
      }
      Defined |= Dependencies.Writes;
      if (!*Continues)
        return false;
      if (Collect)
        for (unsigned R = 0; R < callClobberedRegisterCount(Instruction->Call);
             ++R) {
          Missing[R] = {};
          if (State.Registers[R].unknown()) {
            Missing[R].Kind = CallXMissingFactKind::FunctionReturn;
            Missing[R].Slot = Slot;
            Missing[R].InputRegister = R;
          }
        }
    } else {
      const auto Dependencies = instructionDependencies(*Instruction);
      if (Collect) {
        Context.ReuseInputRegisters |= Dependencies.Reads & ~Defined;
        Context.ObservableInputRegisters |= Dependencies.Reads & ~Defined;
        Context.ReuseReadsMemory |= Dependencies.Memory;
      }
      Defined |= Dependencies.Writes;
      if (Instruction->Op == Operation::Store) {
        Context.HasInlineStores = true;
        Context.PreservesMemory = false;
      }
      if (Collect && Instruction->Op == Operation::Store) {
        bool Restored = RestoringStore == Slot;
        if (Restored) {
          RestoringStore.reset();
        } else if (Context.Generic) {
          auto Restore = restoredEntryWord(*Instruction, Block, State);
          if (!Restore)
            return Restore.takeError();
          RestoringStore = *Restore;
          Restored = RestoringStore.has_value();
        }
        // These effects guard memory visible after a matched return. The
        // ordinary transfer still sees both writes and every intervening read.
        if (!Restored)
          addMemoryAccessEffects(Context.Effects, *Instruction, State,
                                 Instruction->Dst);
      }
      if (Collect && Instruction->Op == Operation::Load) {
        addMemoryReadEffects(Context.ReadEffects, *Instruction, State);
      }
      if (auto Error = captureStoredReturn(Context, *Instruction, State))
        return std::move(Error);
      if (Context.Generic)
        if (auto Error = transferInputExpression(*Instruction, State))
          return std::move(Error);
      transfer(*Instruction, State, Collect ? &Missing : nullptr);
      if (Instruction->Op == Operation::Load && State.CompletedPrefix)
        if (auto Error = bindCheckedBoxFields(Context, *Instruction, State))
          return std::move(Error);
      if (RestoredOrigin)
        State.Origins[Instruction->Dst] = *RestoredOrigin;
    }
  }
  return true;
}

llvm::Expected<bool>
ContextFlow::memoryInputsMatch(const FunctionContext &Candidate,
                               const ContextState &Input,
                               bool &CoveringInputs) {
  // A summary computed with fewer known cells covers an input that keeps
  // every old fact and only adds facts, even when its read range is unknown.
  // Changed or forgotten old cells still need the read-footprint proof below.
  bool Extends = true;
  Candidate.Input.Scratch.Values.visitCells(
      [&](const RegisterValue &Address, const ProvenValueSet &Value) {
        if (Extends && Input.Scratch.Values.readValues(Address) != Value)
          Extends = false;
      });
  if (Extends) {
    CoveringInputs = true;
    return true;
  }
  if (Candidate.ReadEffects.Unknown)
    return false;
  const auto &Before = Candidate.Input.Scratch;
  const auto &After = Input.Scratch;
  const uint64_t Bytes = 2 * sizeof(ScratchState) +
                         Before.retainedByteEstimate() +
                         After.retainedByteEstimate();
  if (auto Error = retain(Bytes))
    return std::move(Error);
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= Bytes; });
  ScratchState UnreadBefore = Before;
  ScratchState UnreadAfter = After;
  Candidate.ReadEffects.invalidate(UnreadBefore, Candidate.Input.Registers,
                                   Program);
  Candidate.ReadEffects.invalidate(UnreadAfter, Input.Registers, Program);
  bool Same = true;
  const auto Check = [&](const ScratchState &Original,
                         const ScratchState &Unread,
                         const ScratchState &Other) {
    Original.Values.visitCells(
        [&](const RegisterValue &Address, const ProvenValueSet &Value) {
          if (Unread.Values.readValues(Address).unknown() &&
              Other.Values.readValues(Address) != Value)
            Same = false;
        });
  };
  Check(Before, UnreadBefore, After);
  Check(After, UnreadAfter, Before);
  return Same;
}

llvm::Expected<FunctionContext *>
ContextFlow::summarize(size_t Entry, const ContextState &Incoming, bool Generic,
                       CallXInputGeneralization *Generalization,
                       bool *ReadProjectedInput) {
  if (ReadProjectedInput)
    *ReadProjectedInput = false;
  const auto Generalized = [&](CallXInputGeneralization Reason) {
    if (Generalization)
      *Generalization = Reason;
    return GenericContexts.at(Entry);
  };
  if (Generalization)
    *Generalization = Generic ? CallXInputGeneralization::UnknownCaller
                              : CallXInputGeneralization::None;
  ContextState Input = Generic ? genericInput() : Incoming;
  // Narrow output cells propagate within the caller, but arbitrary incoming
  // byte snapshots must not displace its four full-word specializations.
  // Project them to unknown at the entry boundary until narrow read
  // dependencies can be represented. Caller memory is restored only after
  // may-write checks.
  Input.Scratch.Memory.clear();
  Input.Scratch.Values.discardNarrowCells();
  const auto Origins = symbolicInputs();
  for (unsigned R = 0; R < kRegisterCount; ++R)
    Input.Origins[R] = Origins[R];
  Input.OriginScratch.clear();
  Input.Postconditions.clear();
  Input.Tagged.reset();
  Input.Predicate.reset();
  Input.NonzeroRegisters = 0;
  Input.ValidatedAccountCountCarriers = 0;
  Input.ValidatedArraySizeCarriers = 0;
  Input.ValidatedInputHasAccount = false;
  Input.ValidatedInputEmpty = false;
  Input.ValidatedAccountCountSpills.clear();
  Input.ValidatedAccountCountSpills.setCoordinates(Coordinates);
  Input.CertifiedArrayAllocation.reset();
  Input.CheckedIndex.reset();
  Input.NonzeroSpills.clear();
  Input.NonzeroSpills.setCoordinates(Coordinates);
  // Incoming names belong to callers, not to the invocation being summarized.
  // Their fields still use the ordinary must-fact join within this summary.
  Input.DefinedCaptures = std::vector<uint64_t>{};
  Input.Nullable.reset();
  // Summary keys use the immutable capture enclosure. Narrow caller bounds
  // stay with its local state and the uncached fixed-cell replay only.
  Input.Scratch.Values.discardCapturedRanges();
  Input.InputExpressions = {};
  Input.InputSpills.clear();
  Input.InputWrites = {};
  Input.Scratch.Values.setCoordinates(Coordinates);
  Input.OriginScratch.Values.setCoordinates(Coordinates);
  Input.InputSpills.setCoordinates(Coordinates);
  if (Generic)
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      CallXInputExpression Expression;
      Expression.Register = R;
      auto ID = inputExpression(Expression);
      if (!ID)
        return ID.takeError();
      Input.InputExpressions[R] = *ID;
    }
  for (unsigned R = 0; R < kRegisterCount; ++R)
    if (!(InputRegisters[Entry] & (uint16_t{1} << R))) {
      ProjectedRegisters += !Generic && !Input.Registers[R].unknown();
      Input.Registers[R] = {};
    }
  if (!Generic) {
    if (!ReadsMemory[Entry] && GenericContexts.contains(Entry) &&
        GenericContexts.at(Entry)->PreservesMemory) {
      ProjectedScratchSnapshots += !Input.Scratch.empty();
      Input.Scratch.clear();
    }
    const auto Frame = Input.Registers[kFramePointerRegister].singleton();
    if (Frame.ValueKind == RegisterValue::Kind::StackAddress &&
        Frame.Offset != 0 && Frame.Offset != INT64_MIN &&
        translateFrameInput(Input, -Frame.Offset))
      ++CanonicalizedFrameInputs;
    const auto It = GenericContexts.find(Entry);
    // Generic mode drops locally known inputs at function calls. Equal entry
    // facts therefore authorize direct reuse only for a function-call-free
    // body; its scalar/syscall transfers are identical in both modes.
    if (It != GenericContexts.end() && It->second->Complete &&
        It->second->Calls.empty() &&
        Input.ValidatedInputBytesIntact ==
            It->second->Input.ValidatedInputBytesIntact &&
        Input.ValidatedInputLayoutIntact ==
            It->second->Input.ValidatedInputLayoutIntact &&
        Input.ValidatedInputCountWordIntact ==
            It->second->Input.ValidatedInputCountWordIntact &&
        Input.CompletedPrefix == It->second->Input.CompletedPrefix &&
        Input.Registers == It->second->Input.Registers &&
        Input.Scratch == It->second->Input.Scratch) {
      ++EquivalentGenericReuses;
      ++CacheHits;
      return Generalized(CallXInputGeneralization::EquivalentGenericInputs);
    }
  }
  llvm::FoldingSetNodeID Key;
  profileInput(Key, Entry, Generic, Input);
  void *InsertPosition = nullptr;
  auto *Found = Cache.FindNodeOrInsertPos(Key, InsertPosition);
  if (Found && Found->Complete && !Generic)
    if (auto Retry = unblockedRecursiveCall(*Found)) {
      auto Released = generalizeRedundantContext(Entry, Input, Retry);
      if (!Released)
        return Released.takeError();
      if (*Released)
        Found = Cache.FindNodeOrInsertPos(Key, InsertPosition);
    }
  if (Found) {
    if (!Found->Complete) {
      if (!Generic && SpecializationBudgetExhausted)
        return Generalized(CallXInputGeneralization::ResourceBudget);
      return llvm::make_error<llvm::StringError>(
          kCallXContextMemoryBudgetDiagnostic, llvm::inconvertibleErrorCode());
    }
    ++CacheHits;
    return Found;
  }
  // Only real caller edges use this conditional projection. Standalone roots
  // retain their own entry assumptions, and generic mode still drops locally
  // known inputs at nested calls, so it is not interchangeable with this mode.
  if (!Generic && Generalization && Specializations.contains(Entry)) {
    const bool AtCapacity = Specializations.at(Entry).size() ==
                            kCallXContextSpecializationsPerEntry;
    for (auto *Candidate : Specializations.at(Entry)) {
      if (!Candidate->Complete)
        continue;
      if (Candidate->Input.ValidatedInputBytesIntact !=
          Input.ValidatedInputBytesIntact)
        continue;
      if (Candidate->Input.ValidatedInputLayoutIntact !=
          Input.ValidatedInputLayoutIntact)
        continue;
      if (Candidate->Input.ValidatedInputCountWordIntact !=
          Input.ValidatedInputCountWordIntact)
        continue;
      if (Candidate->Input.CompletedPrefix != Input.CompletedPrefix)
        continue;
      bool Same = true;
      bool CoveringInputs = false;
      bool RelaxedInputGuards = false;
      for (unsigned R = 0; R < kRegisterCount; ++R)
        if ((Candidate->ReuseInputRegisters & registerBit(R)) &&
            Candidate->Input.Registers[R] != Input.Registers[R]) {
          if (AtCapacity &&
              !(Candidate->ObservableInputRegisters & registerBit(R))) {
            RelaxedInputGuards = true;
            continue;
          }
          const auto Value = Input.Registers[R].singleton();
          if (!AtCapacity ||
              Value.ValueKind != RegisterValue::Kind::UnsignedRange) {
            Same = false;
            break;
          }
          const auto &Before = Candidate->Input.Registers[R];
          const auto Bounds =
              Before.unknown()
                  ? std::optional<UnsignedValueRange>(UnsignedValueRange{})
                  : unsignedValueRange(Before.singleton());
          const auto Narrow = *unsignedValueRange(Value);
          // A completed summary for a wider numeric input remains sound for
          // this interval. Keep pointer identities and nonnumeric inputs
          // exact; wrapping ranges need a different containment proof.
          if (!Bounds || Bounds->Lower > Bounds->Upper ||
              Narrow.Lower > Narrow.Upper || Bounds->Lower > Narrow.Lower ||
              Bounds->Upper < Narrow.Upper) {
            Same = false;
            break;
          }
          CoveringInputs = true;
        }
      if (!Same)
        continue;
      const bool DifferentMemory =
          (Candidate->ReuseReadsMemory || !Candidate->PreservesMemory) &&
          Candidate->Input.Scratch != Input.Scratch;
      if (DifferentMemory || CoveringInputs || RelaxedInputGuards) {
        // Keep exact scratch variants while space remains. The projected
        // output uses may-write effects, which can be less precise than a
        // fresh execution even when the changed input fields are unread.
        if (!AtCapacity || (DifferentMemory && !ReadProjectedInput))
          continue;
        const auto &Generic = *GenericContexts.at(Entry);
        const bool RefinesReturn =
            Candidate->Return &&
            !Candidate->Return->Registers[kReturnRegister].unknown() &&
            (!Generic.Return || Candidate->Return->Registers[kReturnRegister] !=
                                    Generic.Return->Registers[kReturnRegister]);
        const bool AddsFields =
            Candidate->Return &&
            (!Generic.Return || Candidate->Return->Postconditions.size() >
                                    Generic.Return->Postconditions.size());
        // Reuse can retain an internal CALLX proof even when the returned
        // scalar and memory remain unknown. The same register and may-read
        // guards below protect that evidence against changed inputs.
        if (!RefinesReturn && !AddsFields && !Candidate->HasTargetEvidence)
          continue;
        if (DifferentMemory) {
          auto Matches = memoryInputsMatch(*Candidate, Input, CoveringInputs);
          if (!Matches)
            return Matches.takeError();
          if (!*Matches)
            continue;
          *ReadProjectedInput = true;
        }
      }
      ++CacheHits;
      if (CoveringInputs) {
        ++CoveringSpecializedReuses;
        *Generalization = CallXInputGeneralization::CoveringSpecializedInputs;
      } else {
        ++EquivalentSpecializedReuses;
        *Generalization = CallXInputGeneralization::EquivalentSpecializedInputs;
      }
      return Candidate;
    }
  }
  if (!Generic && SpecializationBudgetExhausted)
    return Generalized(CallXInputGeneralization::ResourceBudget);
  if (!Generic && Specializations.contains(Entry) &&
      Specializations.at(Entry).size() ==
          kCallXContextSpecializationsPerEntry) {
    // A loop widening can supersede its earlier precise input. Previous
    // roots may also leave unused variants or orphan parents. Preserve
    // unrelated alternatives within this root; reclaim older graphs only
    // when a new specialization actually needs their space.
    const auto FindVictim = [&]() -> FunctionContext * {
      if (ActiveEntries.contains(Program.Med.Blocks[Entry].StartSlot))
        return nullptr;
      for (auto *Candidate : Specializations.at(Entry)) {
        if (!Candidate->isUnreferencedSolverNode())
          continue;
        if (Candidate->RootGeneration < RootGeneration)
          return Candidate;
        ContextState Widened = Candidate->Input;
        Widened.join(Input, Program, Coordinates);
        if (Widened.ValidatedInputBytesIntact ==
                Input.ValidatedInputBytesIntact &&
            Widened.ValidatedInputLayoutIntact ==
                Input.ValidatedInputLayoutIntact &&
            Widened.ValidatedInputCountWordIntact ==
                Input.ValidatedInputCountWordIntact &&
            Widened.CompletedPrefix == Input.CompletedPrefix &&
            Widened.Registers == Input.Registers &&
            Widened.Scratch == Input.Scratch)
          return Candidate;
      }
      return nullptr;
    };
    auto Victim = FindVictim();
    if (!Victim) {
      reclaimOrphanedContexts(Entry);
      Victim = FindVictim();
    }
    if (Specializations.at(Entry).size() ==
        kCallXContextSpecializationsPerEntry) {
      if (Victim)
        reclaimContext(*Victim);
      else {
        auto Reclaimed = generalizeRedundantContext(Entry, Input, std::nullopt,
                                                    !Generalization);
        if (!Reclaimed)
          return Reclaimed.takeError();
        if (!*Reclaimed)
          return Generalized(CallXInputGeneralization::SpecializationLimit);
      }
    }
    // Removing a FoldingSet node invalidates the earlier insertion position.
    Cache.FindNodeOrInsertPos(Key, InsertPosition);
  }
  const uint64_t ContextBytes = sizeof(FunctionContext) + stateBytes(Input);
  // Stable IDs retain vector slots and reclamation/graph traversal metadata
  // even after an unreferenced solver-only node has been reclaimed.
  constexpr uint64_t StableIDBytes = 3 * sizeof(size_t);
  const uint64_t VariantIndexBytes =
      !Generic && !Specializations.contains(Entry)
          ? sizeof(decltype(Specializations)::value_type) + 4 * sizeof(void *)
          : 0;
  if (auto Error = retain(ContextBytes + StableIDBytes + VariantIndexBytes))
    return std::move(Error);
  auto Owned =
      std::make_unique<FunctionContext>(Contexts.size(), Entry, Input, Generic);
  Owned->RootGeneration = RootGeneration;
  FunctionContext &Context = *Owned;
  Context.RetainedBytes = ContextBytes;
  Cache.InsertNode(&Context, InsertPosition);
  Contexts.push_back(std::move(Owned));
  if (Generic)
    GenericContexts.emplace(Entry, &Context);
  else
    Specializations[Entry].push_back(&Context);
  const size_t EntrySlot = Program.Med.Blocks[Entry].StartSlot;
  ActiveEntries.insert(EntrySlot);
  const auto Leave = llvm::scope_exit([&] { ActiveEntries.erase(EntrySlot); });
  const auto ReleaseMemoryPaths = llvm::scope_exit([&] {
    const auto First = CompletedMemoryPaths.lower_bound({Context.ID, 0});
    const auto Last = CompletedMemoryPaths.upper_bound(
        {Context.ID, std::numeric_limits<unsigned>::max()});
    for (auto It = First; It != Last; ++It)
      RetainedBytes -= It->second.ChargedBytes;
    CompletedMemoryPaths.erase(First, Last);
  });

  std::map<size_t, BlockState> States;
  std::deque<size_t> Worklist;
  // Leaf CFGs merge predecessor ranges before naming stored return values.
  // Concrete indirect sites also converge before requesting their callees
  // again. Other callers keep FIFO order so their early demands do not
  // displace later bounded callee specializations.
  // Checked callers can carry a completed parser object through a join.
  // Merge incoming paths before replaying its callees with the joined object.
  const bool CheckedCaller =
      !Generic && (Input.CompletedPrefix || Input.ValidatedInputLayoutIntact);
  const bool Ordered = !ContainsCalls[Entry] || CheckedCaller ||
                       (!Generic && !GenericContexts.at(Entry)->Sites.empty());
  const auto Later = [&](size_t Left, size_t Right) {
    return BlockOrder[Left] > BlockOrder[Right];
  };
  const auto Queue = [&](size_t Block) {
    Worklist.push_back(Block);
    if (Ordered)
      std::push_heap(Worklist.begin(), Worklist.end(), Later);
  };
  uint64_t SolverBytes = 0;
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= SolverBytes; });
  const auto StateCharge = [](const ContextState &State) {
    return stateBytes(State) + sizeof(decltype(States)::value_type) +
           6 * sizeof(void *);
  };
  const auto Enqueue = [&](size_t BlockID, const ContextState &Incoming,
                           uint16_t Defined) -> llvm::Error {
    const auto ProjectInputs = [&](ContextState &State) {
      uint16_t Inputs =
          InputRegisters[BlockID] | registerBit(kFramePointerRegister);
      // A literal comparand is still read by the local scalar proof while
      // the tested value is live, even if machine instructions next redefine
      // that literal's register. Other dead values still project to unknown.
      if (State.Predicate && (State.Predicate->operands() & Inputs))
        for (unsigned R = 0; R < kRegisterCount; ++R)
          if ((State.Predicate->operands() & registerBit(R)) &&
              State.Registers[R].singleton().ValueKind ==
                  RegisterValue::Kind::Constant)
            Inputs |= registerBit(R);
      State.forgetScalarRegisters(AllRegisters & ~Inputs);
      State.ValidatedAccountCountCarriers &= Inputs;
      State.ValidatedArraySizeCarriers &= Inputs;
      for (unsigned R = 0; R < kRegisterCount; ++R)
        if (!(Inputs & registerBit(R))) {
          State.Registers[R] = {};
          State.Origins[R] = {};
          State.InputExpressions[R].reset();
        }
      if (State.Tagged)
        State.Tagged->Registers &= Inputs;
      if (State.CompletedPrefix) {
        State.CompletedPrefix->forgetRegisters(AllRegisters & ~Inputs);
      }
      if (State.Nullable) {
        State.Nullable->Registers &= Inputs;
        if (!State.Nullable->Registers)
          State.Nullable.reset();
      }
      if (!ReadsMemory[BlockID])
        State.InputWrites = {};
    };
    auto It = States.find(BlockID);
    if (It == States.end()) {
      ContextState Input = Incoming;
      ProjectInputs(Input);
      const uint64_t Bytes = StateCharge(Input);
      if (auto Error = retain(Bytes))
        return Error;
      SolverBytes += Bytes;
      States.emplace(BlockID, BlockState{std::move(Input), true, Defined});
      Queue(BlockID);
      return llvm::Error::success();
    }
    // A sole predecessor supplies the complete current input. Joining its
    // earlier solver result invents an extra path and can overflow the bounded
    // set of captured return identities as a callee specialization changes.
    // Entry blocks also carry the invocation input; real joins retain the meet.
    const bool Replace = BlockID != Entry && PredecessorCounts[BlockID] == 1;
    ContextState Merged = Replace ? Incoming : It->second.Entry;
    if (!Replace)
      if (auto Error = joinCapturedStates(Context, BlockID, Merged, Incoming))
        return Error;
    ProjectInputs(Merged);

    const uint16_t MergedDefinitions =
        Replace ? Defined : It->second.DefinitelyWritten & Defined;
    if (Merged.ValidatedInputBytesIntact ==
            It->second.Entry.ValidatedInputBytesIntact &&
        Merged.ValidatedInputLayoutIntact ==
            It->second.Entry.ValidatedInputLayoutIntact &&
        Merged.ValidatedInputCountWordIntact ==
            It->second.Entry.ValidatedInputCountWordIntact &&
        Merged.CompletedPrefix == It->second.Entry.CompletedPrefix &&
        Merged.ValidatedAccountCountCarriers ==
            It->second.Entry.ValidatedAccountCountCarriers &&
        Merged.ValidatedArraySizeCarriers ==
            It->second.Entry.ValidatedArraySizeCarriers &&
        Merged.ValidatedInputHasAccount ==
            It->second.Entry.ValidatedInputHasAccount &&
        Merged.ValidatedInputEmpty == It->second.Entry.ValidatedInputEmpty &&
        Merged.ValidatedAccountCountSpills ==
            It->second.Entry.ValidatedAccountCountSpills &&
        Merged.CertifiedArrayAllocation ==
            It->second.Entry.CertifiedArrayAllocation &&
        Merged.CheckedIndex == It->second.Entry.CheckedIndex &&
        Merged.Registers == It->second.Entry.Registers &&
        Merged.Scratch == It->second.Entry.Scratch &&
        Merged.Origins == It->second.Entry.Origins &&
        Merged.OriginScratch == It->second.Entry.OriginScratch &&
        Merged.Postconditions == It->second.Entry.Postconditions &&
        Merged.InputExpressions == It->second.Entry.InputExpressions &&
        Merged.InputSpills == It->second.Entry.InputSpills &&
        Merged.InputWrites == It->second.Entry.InputWrites &&
        Merged.Tagged == It->second.Entry.Tagged &&
        Merged.DefinedCaptures == It->second.Entry.DefinedCaptures &&
        Merged.Nullable == It->second.Entry.Nullable &&
        Merged.Predicate == It->second.Entry.Predicate &&
        Merged.NonzeroRegisters == It->second.Entry.NonzeroRegisters &&
        Merged.NonzeroSpills == It->second.Entry.NonzeroSpills &&
        MergedDefinitions == It->second.DefinitelyWritten)
      return llvm::Error::success();
    const uint64_t OldCharge = StateCharge(It->second.Entry);
    const uint64_t NewCharge = StateCharge(Merged);
    if (NewCharge > OldCharge) {
      if (auto Error = retain(NewCharge - OldCharge))
        return Error;
      SolverBytes += NewCharge - OldCharge;
    } else {
      RetainedBytes -= OldCharge - NewCharge;
      SolverBytes -= OldCharge - NewCharge;
    }
    It->second.Entry = std::move(Merged);
    It->second.DefinitelyWritten = MergedDefinitions;
    if (!It->second.Queued) {
      Queue(BlockID);
      It->second.Queued = true;
    }
    return llvm::Error::success();
  };
  if (auto Error = Enqueue(Entry, Input, 0))
    return std::move(Error);
  while (!Worklist.empty()) {
    size_t BlockID;
    if (Ordered) {
      std::pop_heap(Worklist.begin(), Worklist.end(), Later);
      BlockID = Worklist.back();
      Worklist.pop_back();
    } else {
      BlockID = Worklist.front();
      Worklist.pop_front();
    }
    BlockState &Block = States.at(BlockID);
    Block.Queued = false;
    ContextState State = Block.Entry;
    uint16_t Defined = Block.DefinitelyWritten;
    auto Continues = replay(Context, BlockID, State, Defined, false);
    if (!Continues)
      return Continues.takeError();
    if (*Continues) {
      const auto &MedBlock = Program.Med.Blocks[BlockID];
      const auto Selected =
          knownBranchSuccessor(Index.find(MedBlock.EndSlot - 1), State);
      for (size_t E = Offsets[BlockID]; E < Offsets[BlockID + 1]; ++E) {
        if (Selected &&
            Program.Med.Blocks[Successors[E]].StartSlot != *Selected) {
          ++SkippedConstantBranchSuccessors;
          continue;
        }
        ContextState SuccessorState = State;
        const size_t NextSlot = Program.Med.Blocks[Successors[E]].StartSlot;
        auto TaggedReachable =
            refineTaggedBranch(Context, MedBlock, NextSlot, SuccessorState);
        if (!TaggedReachable)
          return TaggedReachable.takeError();
        if (!*TaggedReachable)
          continue;
        if (auto Error =
                refineLoadedEquality(MedBlock, NextSlot, SuccessorState))
          return std::move(Error);
        if (!refineAddressBranch(MedBlock, Index, NextSlot, SuccessorState,
                                 Program, *CapturedAddresses,
                                 ReturnCarriers[Successors[E]]))
          continue;
        // Reverse postorder identifies a DFS backedge even when the bytecode
        // places an acyclic continuation before its allocating predecessor.
        // Every repeated definition crosses such an edge to its rank or
        // earlier. Captures defined before an inner loop remain fixed.
        if (BlockOrder[Successors[E]] <= BlockOrder[BlockID])
          if (auto Error = widenCapturedState(SuccessorState, Context.ID,
                                              BlockOrder[Successors[E]]))
            return std::move(Error);
        if (auto Error = Enqueue(Successors[E], SuccessorState, Defined))
          return std::move(Error);
      }
    }
  }
  // A common store-tag/exit tail destroys the correlation at its entry join.
  // Recover its complete partition from converged predecessor exits only.
  // Other return shapes remain in the ordinary pointwise domain.
  std::optional<size_t> TaggedTail;
  std::optional<size_t> ReturnTail;
  std::optional<std::pair<RegisterValue, unsigned>> StoredTag;
  const MedInstruction *TagStore = nullptr;
  size_t ReturnBlocks = 0;
  for (const auto &[BlockID, Block] : States) {
    const auto &MedBlock = Program.Med.Blocks[BlockID];
    const auto *Last = Index.find(MedBlock.EndSlot - 1);
    if (!Last || Last->Op != Operation::Exit)
      continue;
    ++ReturnBlocks;
    ReturnTail = BlockID;
    const auto *First = Index.find(MedBlock.StartSlot);
    if (First && First->Op == Operation::Store &&
        First->Form == OperandForm::StoreReg &&
        First->Slot + First->SlotWidth == Last->Slot && BlockID != Entry) {
      TaggedTail = BlockID;
      TagStore = First;
    }
  }
  if (ReturnBlocks != 1)
    TaggedTail.reset();
  std::optional<TaggedMemory> TaggedReturn;
  uint64_t TaggedBytes = 0;
  bool RejectedTag = false;
  const auto ReleaseTagged =
      llvm::scope_exit([&] { RetainedBytes -= TaggedBytes; });
  const auto NumericTags = [](const ProvenValueSet &Tags) {
    return !Tags.unknown() &&
           llvm::all_of(Tags.values(), [](const RegisterValue &Value) {
             const auto Bounds = unsignedValueRange(Value);
             return Bounds && Bounds->Lower <= Bounds->Upper;
           });
  };
  const auto CollectTagged = [&](size_t BlockID,
                                 const ContextState &State) -> llvm::Error {
    if (!TaggedTail || (!TagStore && !StoredTag) || RejectedTag ||
        !llvm::is_contained(llvm::ArrayRef(Successors)
                                .slice(Offsets[BlockID],
                                       Offsets[BlockID + 1] - Offsets[BlockID]),
                            *TaggedTail))
      return llvm::Error::success();
    const auto &MedBlock = Program.Med.Blocks[BlockID];
    const auto Selected =
        knownBranchSuccessor(Index.find(MedBlock.EndSlot - 1), State);
    const size_t TailSlot = Program.Med.Blocks[*TaggedTail].StartSlot;
    if (Selected && *Selected != TailSlot)
      return llvm::Error::success();
    const uint64_t Temporary = stateBytes(State);
    if (auto Error = retain(Temporary))
      return Error;
    const auto Release = llvm::scope_exit([&] { RetainedBytes -= Temporary; });
    ContextState Path = State;
    auto TaggedReachable =
        refineTaggedBranch(Context, MedBlock, TailSlot, Path);
    if (!TaggedReachable)
      return TaggedReachable.takeError();
    if (!*TaggedReachable)
      return llvm::Error::success();
    if (auto Error = refineLoadedEquality(MedBlock, TailSlot, Path))
      return Error;
    if (!refineAddressBranch(MedBlock, Index, TailSlot, Path, Program,
                             *CapturedAddresses, ReturnCarriers[*TaggedTail]))
      return llvm::Error::success();
    if (BlockOrder[*TaggedTail] <= BlockOrder[BlockID])
      if (auto Error =
              widenCapturedState(Path, Context.ID, BlockOrder[*TaggedTail]))
        return Error;
    unsigned Width;
    ProvenValueSet Tag;
    RegisterValue Address;
    if (TagStore) {
      Width = TagStore->Width / kBitsPerByte;
      Tag = truncateStoredValue(Path.Registers[TagStore->Src], Width);
      refineOrigins(Context, Path);
      RegisterState Entry{};
      Entry[0] = Path.Origins[TagStore->Dst].singleton();
      Address = substituteOrigin(
          {RegisterValue::Kind::StackAddress, 1, TagStore->Offset}, Entry,
          Program);
      if (auto Error = visit())
        return Error;
      transfer(*TagStore, Path, nullptr);
    } else {
      // Re-execute the complete cleanup on each converged incoming path. Its
      // writes must invalidate tags and payloads before any partition escapes.
      uint16_t Defined = 0;
      auto Continues = replay(Context, *TaggedTail, Path, Defined, false);
      if (!Continues)
        return Continues.takeError();
      if (!*Continues)
        return llvm::Error::success();
      Address = StoredTag->first;
      Width = StoredTag->second;
      Tag = Path.Postconditions.read(Address, Width);
    }
    if (!NumericTags(Tag) ||
        Address.ValueKind == RegisterValue::Kind::Unknown ||
        (TaggedReturn &&
         (TaggedReturn->Address != Address || TaggedReturn->Width != Width))) {
      RejectedTag = true;
      return llvm::Error::success();
    }
    if (!TaggedReturn)
      TaggedReturn = TaggedMemory{Address, Width, 0, {}, {}};
    TaggedMemoryCase Case;
    Case.Tags = Tag;
    Case.Postconditions = std::move(Path.Postconditions);
    Case.Postconditions.discardInputCopies();
    Case.Postconditions.store(Address, Width, Tag, &Program,
                              CapturedAddresses.get());
    Case.Values.setCoordinates(Coordinates);
    // A specialized path can separate an absolute cell from an actual output
    // pointer even when formal postconditions cannot. Keep that fact with its
    // tag; call-site binding above excludes it when incoming memory changes.
    Case.Values.includeCells(Path.Scratch.Values, [&](const auto &Cell) {
      return Cell.ValueKind == RegisterValue::Kind::Constant ||
             (Cell.ValueKind == RegisterValue::Kind::SymbolicAddress &&
              CaptureDefinitions[Cell.Value].Owner == Context.ID);
    });
    Case.Values.refineCapturedRanges(Path.Scratch.Values);
    collectTaggedBorrowCells(Case, Path.CompletedPrefix, Path.Scratch.Values,
                             Context.Input.Registers[1].singleton(),
                             Coordinates);
    Case.DefinedCaptures = std::move(Path.DefinedCaptures);
    std::erase_if(Case.DefinedCaptures, [&](uint64_t Capture) {
      return CaptureDefinitions[Capture].Owner != Context.ID;
    });
    auto Existing = llvm::find_if(TaggedReturn->Cases, [&](const auto &Old) {
      return Old.Tags == Case.Tags;
    });
    if (Existing == TaggedReturn->Cases.end()) {
      if (TaggedReturn->Cases.size() == kCallXContextValueAlternatives) {
        RejectedTag = true;
        return llvm::Error::success();
      }
      TaggedReturn->Cases.push_back(std::move(Case));
    } else {
      const uint64_t JoinTemporary =
          sizeof(StoredRegisterMemory) +
          Existing->Values.retainedByteEstimate() +
          Case.Values.retainedByteEstimate() +
          Existing->BorrowCells.retainedByteEstimate() +
          Case.BorrowCells.retainedByteEstimate();
      if (auto Error = retain(JoinTemporary))
        return Error;
      const auto ReleaseJoin =
          llvm::scope_exit([&] { RetainedBytes -= JoinTemporary; });
      joinDefinedObjectFields(Existing->Values, Existing->DefinedCaptures,
                              Case.Values, Case.DefinedCaptures);
      meetTaggedBorrowCells(*Existing, Case);
      Existing->Postconditions.meet(Case.Postconditions);
      for (uint64_t Capture : Case.DefinedCaptures) {
        auto &Captures = Existing->DefinedCaptures;
        const auto Position =
            std::lower_bound(Captures.begin(), Captures.end(), Capture);
        if (Position == Captures.end() || *Position != Capture)
          Captures.insert(Position, Capture);
      }
    }
    const uint64_t Bytes = TaggedReturn->retainedByteEstimate();
    if (Bytes > TaggedBytes) {
      if (auto Error = retain(Bytes - TaggedBytes))
        return Error;
    } else {
      RetainedBytes -= TaggedBytes - Bytes;
    }
    TaggedBytes = Bytes;
    return llvm::Error::success();
  };
  // Publish no provisional call or target: replay only the fixed-point entry
  // states. Cache nodes created while converging are not automatically roots.
  for (const auto &[BlockID, Block] : States) {
    ContextState State = Block.Entry;
    uint16_t Defined = Block.DefinitelyWritten;
    auto Continues = replay(Context, BlockID, State, Defined, true);
    if (!Continues)
      return Continues.takeError();
    if (!*Continues)
      continue;
    if (auto Error = CollectTagged(BlockID, State))
      return std::move(Error);
    const MedBlock &MedBlock = Program.Med.Blocks[BlockID];
    const MedInstruction *Last = Index.find(MedBlock.EndSlot - 1);
    if (!Last || Last->Op != Operation::Exit)
      continue;
    if (!Context.Return) {
      Context.Return = std::move(State);
    } else {
      if (auto Error = joinStates(*Context.Return, State))
        return std::move(Error);
    }
  }
  if (!TagStore && ReturnBlocks == 1 && ReturnTail != Entry && Context.Return) {
    const auto &Tail = Program.Med.Blocks[*ReturnTail];
    bool CallFree = true;
    for (size_t Slot = Tail.StartSlot; Slot < Tail.EndSlot; ++Slot)
      if (const auto *Instruction = Index.find(Slot))
        CallFree &= Instruction->Call == CallKind::None;
    if (CallFree) {
      // The pointwise return supplies a candidate field, never its conditional
      // payload. Every reachable predecessor must still supply known numeric
      // tag values after replaying the shared cleanup. Overlapping tag ranges
      // retain all their possible payloads when the caller selects a case.
      Context.Return->Postconditions.visitScalarValues(
          [&](const RegisterValue &Address, unsigned Width,
              const ProvenValueSet &Values) {
            if (!StoredTag && NumericTags(Values) &&
                Values.singleton().ValueKind != RegisterValue::Kind::Constant)
              StoredTag = {Address, Width};
          });
      if (StoredTag) {
        TaggedTail = ReturnTail;
        for (const auto &[BlockID, Block] : States) {
          if (!llvm::is_contained(
                  llvm::ArrayRef(Successors)
                      .slice(Offsets[BlockID],
                             Offsets[BlockID + 1] - Offsets[BlockID]),
                  *TaggedTail))
            continue;
          const uint64_t Temporary = stateBytes(Block.Entry);
          if (auto Error = retain(Temporary))
            return std::move(Error);
          const auto Release =
              llvm::scope_exit([&] { RetainedBytes -= Temporary; });
          ContextState State = Block.Entry;
          uint16_t Defined = Block.DefinitelyWritten;
          auto Continues = replay(Context, BlockID, State, Defined, false);
          if (!Continues)
            return Continues.takeError();
          if (*Continues)
            if (auto Error = CollectTagged(BlockID, State))
              return std::move(Error);
          if (RejectedTag)
            break;
        }
      }
    }
  }
  if (!RejectedTag && TaggedReturn && TaggedReturn->Cases.size() > 1) {
    llvm::sort(TaggedReturn->Cases, [](const auto &A, const auto &B) {
      return std::lexicographical_compare(
          A.Tags.values().begin(), A.Tags.values().end(),
          B.Tags.values().begin(), B.Tags.values().end(),
          [](const RegisterValue &Left, const RegisterValue &Right) {
            return std::tie(Left.ValueKind, Left.Value, Left.Offset) <
                   std::tie(Right.ValueKind, Right.Value, Right.Offset);
          });
    });
    Context.TaggedReturn = std::move(TaggedReturn);
    Context.RetainedBytes += TaggedBytes;
    TaggedBytes = 0;
  }
  Context.HasTargetEvidence = llvm::any_of(Context.Sites, [](const auto &Site) {
    return Site.TargetAddress || !Site.TargetValueAlternatives.unknown();
  });
  for (const auto &Edge : Context.Calls)
    Context.HasTargetEvidence |=
        !Edge.InputExpressionTargets.empty() ||
        (Edge.CalleeSummaryID &&
         Contexts[*Edge.CalleeSummaryID]->HasTargetEvidence);
  if (!Context.Generic && Context.Return) {
    const auto &Template = *GenericContexts.at(Entry);
    // The completed generic proof covers every entry binding. A specialized
    // replay can lose the saved input-load expression without losing that
    // proof that the caller's bytes are unchanged on return.
    if (Template.Complete && Template.Return) {
      if (Template.PreservesMemory)
        Context.Effects = {};
      // Nested calls can exhaust their variants even when this caller still
      // specializes. Reuse an explicit all-input literal proof. Expression-
      // backed results keep their existing instantiation and variant demand;
      // flattening those results here can displace later caller proofs.
      if (!Template.Return->InputExpressions[kReturnRegister])
        refineLiteralReturn(*Context.Return, *Template.Return);
    }
  }
  if (Context.Return) {
    if (const auto &Complete = Context.Return->CompletedPrefix) {
      std::optional<RegisterValue> Output;
      bool Ambiguous = false;
      Complete->Cells.visitScalarCells([&](const RegisterValue &CountCell,
                                           unsigned Width,
                                           const ProvenValueSet &Value) {
        if (Width != sizeof(uint64_t) ||
            Value.singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 4, 0})
          return;
        const auto ArrayCell = memoryAddress(CountCell, -8);
        const auto Base = memoryAddress(CountCell, -24);
        if (!ArrayCell || !Base ||
            Complete->Cells.readValues(*ArrayCell).singleton() !=
                RegisterValue{RegisterValue::Kind::Constant, 3, 0})
          return;
        if (Output && *Output != *Base)
          Ambiguous = true;
        else
          Output = *Base;
      });
      if (!Ambiguous)
        Context.CompletedArrayOutput = Output;
    }
    if (auto Error = retain(stateBytes(*Context.Return)))
      return std::move(Error);
    Context.RetainedBytes += stateBytes(*Context.Return);
  }
  const uint64_t AccessBytes = (Context.Effects.Writes.capacity() +
                                Context.ReadEffects.Writes.capacity()) *
                               sizeof(MemoryWrite);
  if (auto Error = retain(AccessBytes))
    return std::move(Error);
  Context.RetainedBytes += AccessBytes;
  Context.WritesOnlyOwnAndChildFrames =
      !Context.Effects.Unknown && Context.Effects.Writes.empty();
  Context.PreservesMemory =
      Context.WritesOnlyOwnAndChildFrames && !Context.Effects.WritesFrames;
  Context.Complete = true;
  return &Context;
}

llvm::Error ContextFlow::collectEntryPrefixes(CallXContextReport &Report) {
  std::map<size_t, size_t> Prefixes;
  for (const MedInstruction &Instruction : Program.Med.Instructions) {
    if (Instruction.Call != CallKind::Internal || !Instruction.CallTarget)
      continue;
    const auto It = ByEntry.find(*Instruction.CallTarget);
    if (It == ByEntry.end())
      continue;
    const auto *Last = Index.find(Program.Med.Blocks[It->second].EndSlot - 1);
    if (Last && Last->Op == Operation::CallX &&
        Last->Call == CallKind::Indirect)
      Prefixes.emplace(*Instruction.CallTarget, It->second);
  }
  Report.EntryPrefixCallXCount = Prefixes.size();
  if (Prefixes.empty())
    return llvm::Error::success();
  // Preserve the independently caller-seeded prefix proofs when unrelated
  // return paths consume a whole-function summary's variant capacity.
  const ScratchFlow Flow(Program, Index, ScratchLoadPolicy::ProvenValues);
  Report.PrefixScratchPrecision = Flow.statistics().Precision;
  const uint64_t FlowBytes = Flow.statistics().PeakRetainedByteEstimate;
  if (auto Error = retain(FlowBytes))
    return Error;
  const auto Release = llvm::scope_exit([&] { RetainedBytes -= FlowBytes; });
  for (const MedBlock &Block : Program.Med.Blocks) {
    ContextState Caller;
    const RegisterState *Registers = Flow.entryRegisters(Block.ID);
    for (unsigned R = 0; R < kRegisterCount; ++R)
      Caller.Registers[R] = Registers ? (*Registers)[R] : Block.Inputs[R];
    Caller.Scratch = Flow.entryState(Block.ID);
    for (size_t Slot = Block.StartSlot; Slot < Block.EndSlot; ++Slot) {
      const MedInstruction *Instruction = Index.find(Slot);
      if (!Instruction)
        continue;
      if (auto Error = visit())
        return Error;
      if (Instruction->Call == CallKind::Internal && Instruction->CallTarget &&
          Prefixes.contains(*Instruction->CallTarget)) {
        const size_t Entry = Prefixes.at(*Instruction->CallTarget);
        ContextState Callee = Caller;
        pushAbstractFrame(Callee, Program);
        FunctionContext Context(0, Entry, Callee, false);
        MissingRegisters Missing;
        for (unsigned R = 0; R < kRegisterCount; ++R)
          if (Callee.Registers[R].unknown()) {
            Missing[R].Kind = CallXMissingFactKind::IncomingRegister;
            Missing[R].InputRegister = R;
          }
        const MedBlock &Prefix = Program.Med.Blocks[Entry];
        CallXContextEvidence Evidence;
        for (size_t S = Prefix.StartSlot; S < Prefix.EndSlot; ++S) {
          const auto *Current = Index.find(S);
          if (!Current)
            continue;
          if (auto Error = visit())
            return Error;
          if (S == Prefix.EndSlot - 1)
            Evidence = evidence(Context, *Current, Callee, Missing, false);
          else
            transfer(*Current, Callee, &Missing);
        }
        Evidence.EntryPrefixOnly = true;
        Evidence.CallerSlot = Slot;
        if (hasRegisteredLegacyRuntime(*Instruction)) {
          Evidence.Result = CallXContextResult::LegacyRuntimeMayMutateArguments;
          Evidence.TargetAddress.reset();
          Evidence.TargetSlot.reset();
          Evidence.TargetValueAlternatives = {};
          Evidence.Missing = {};
        }
        if (Report.Contexts.size() + Report.UnresolvedCallXSlots.size() ==
            kCallXContextOutputElementBudget)
          return llvm::make_error<llvm::StringError>(
              kCallXContextOutputBudgetDiagnostic,
              llvm::inconvertibleErrorCode());
        if (auto Error = retain(sizeof(Evidence)))
          return Error;
        Report.Contexts.push_back(std::move(Evidence));
      }
      transfer(*Instruction, Caller, nullptr);
    }
  }
  return llvm::Error::success();
}

llvm::Expected<CallXContextReport> ContextFlow::run() {
  CallXContextReport Report;
  Report.AssumesValidContiguousInput = Options.AssumeValidContiguousInput;
  Report.AssumesZeroHeapWord = Options.AssumeZeroHeapWord;
  Report.AssumesNeverReturningSyscalls = Options.AssumeNeverReturningSyscalls;
  if (auto Error = retain(sizeof(StoredMemoryCoordinates) +
                          sizeof(SymbolicAddressSpace) + 4 * sizeof(void *) +
                          BlockOrder.capacity() * sizeof(size_t) +
                          PredecessorCounts.capacity() * sizeof(uint8_t)))
    return std::move(Error);
  std::set<size_t> Roots;
  std::vector<bool> HasPredecessor(Program.Med.Blocks.size());
  for (size_t Successor : Successors)
    HasPredecessor[Successor] = true;
  for (const Function &Function : Program.High.Functions)
    Roots.insert(Function.EntrySlot);
  Roots.insert(Program.Low.EntrySlot);
  for (const MedBlock &Block : Program.Med.Blocks)
    if (!HasPredecessor[Block.ID])
      Roots.insert(Block.StartSlot);
  for (const MedInstruction &Instruction : Program.Med.Instructions) {
    if (Instruction.Call == CallKind::Internal && Instruction.CallTarget) {
      Roots.insert(*Instruction.CallTarget);
    }
    if (Instruction.Op == Operation::CallX &&
        Instruction.Call == CallKind::Indirect) {
      if (Report.UnresolvedCallXSlots.size() ==
          kCallXContextOutputElementBudget)
        return llvm::make_error<llvm::StringError>(
            kCallXContextOutputBudgetDiagnostic,
            llvm::inconvertibleErrorCode());
      Report.UnresolvedCallXSlots.push_back(Instruction.Slot);
    }
  }
  if (Report.UnresolvedCallXSlots.empty())
    return Report;
  if (auto Error = computeReturnReachability())
    return std::move(Error);
  if (auto Error = computeInputDependencies())
    return std::move(Error);
  if (auto Error = collectEntryPrefixes(Report))
    return std::move(Error);
  // Build sound all-unknown-input summaries first. They are reusable across
  // arbitrary caller facts and remain available if specialization widens.
  for (size_t Slot : Roots) {
    const auto It = ByEntry.find(Slot);
    if (It == ByEntry.end())
      continue;
    auto Root = summarize(It->second, ContextState{}, true);
    if (!Root)
      return Root.takeError();
    publishRoot(**Root);
  }
  // A checked program entry is the source of the conditional parser facts.
  // Analyze it before unrelated roots can consume the global work budget;
  // generic summaries above remain available for every entry.
  std::vector<size_t> RootOrder;
  RootOrder.reserve(Roots.size());
  if (Options.AssumeValidContiguousInput &&
      Roots.contains(Program.Low.EntrySlot))
    RootOrder.push_back(Program.Low.EntrySlot);
  for (size_t Slot : Roots)
    if (RootOrder.empty() || Slot != RootOrder.front())
      RootOrder.push_back(Slot);
  for (size_t Slot : RootOrder) {
    const auto It = ByEntry.find(Slot);
    if (It == ByEntry.end())
      continue;
    if (!ReachesCallX[It->second]) {
      // Generic roots remain published. A root with no statically reachable
      // unresolved CALLX cannot add site evidence; any caller can still demand
      // its specialized return/memory summary through summarize().
      ++SkippedNonCallXRoots;
      continue;
    }
    ++RootGeneration;
    ContextState Input;
    // Whole-function replay starts at the loader's virtual predecessor. The
    // global block fixed point may already have joined unrelated roots or
    // backedges into this block. Our CFG solver joins real backedges itself;
    // ordinary calls to this same slot retain their actual caller inputs.
    const auto Boundary = Slot == Program.Low.EntrySlot
                              ? programEntryRegisterFacts(Program)
                              : Program.Med.Blocks[It->second].Inputs;
    for (unsigned R = 0; R < kRegisterCount; ++R)
      Input.Registers[R] = Boundary[R];
    if (Slot == Program.Low.EntrySlot) {
      if (Options.AssumeValidContiguousInput)
        Input.Scratch.Values.writeValues(
            kInputStart, unsignedRangeValue({0, kMaxInstructionAccountCount}));
      Input.ValidatedInputBytesIntact = Options.AssumeValidContiguousInput;
      Input.ValidatedInputLayoutIntact = Options.AssumeValidContiguousInput;
      Input.ValidatedInputCountWordIntact = Options.AssumeValidContiguousInput;
      if (Options.AssumeZeroHeapWord)
        Input.Scratch.Values.write(kHeapStart,
                                   {RegisterValue::Kind::Constant, 0});
    }
    auto Root = summarize(It->second, Input);
    if (!Root) {
      if (!SpecializationBudgetExhausted)
        return Root.takeError();
      llvm::consumeError(Root.takeError());
      continue;
    }
    publishRoot(**Root);
  }

  const size_t Unreached = std::numeric_limits<size_t>::max();
  std::vector<size_t> Depth(Contexts.size(), Unreached);
  std::deque<size_t> Worklist;
  for (const auto &Context : Contexts)
    if (Context && Context->IsRoot) {
      Depth[Context->ID] = 0;
      Worklist.push_back(Context->ID);
    }
  while (!Worklist.empty()) {
    const size_t ID = Worklist.front();
    Worklist.pop_front();
    for (const auto &Call : Contexts[ID]->Calls)
      if (Call.CalleeSummaryID &&
          Depth[*Call.CalleeSummaryID] > Depth[ID] + 1) {
        Depth[*Call.CalleeSummaryID] = Depth[ID] + 1;
        Worklist.push_back(*Call.CalleeSummaryID);
      }
  }
  size_t InputExpressionProofElements = 0;
  size_t ReturnInputElements = 0;
  size_t MemoryGuardElements = InputMemoryGuards.size();
  for (const auto &Guard : InputMemoryGuards)
    MemoryGuardElements += Guard.Writes.size();
  const auto AddSites = [&](const FunctionContext &Context,
                            const ContextCall *Edge) {
    size_t Instantiated = 0;
    for (auto Site : Context.Sites) {
      if (Edge && Instantiated < Edge->InputExpressionTargets.size() &&
          Edge->InputExpressionTargets[Instantiated].CallXSlot ==
              Site.CallXSlot)
        Site = Edge->InputExpressionTargets[Instantiated++];
      Site.IsRootContext = !Edge;
      if (Edge) {
        Site.CallerSlot = Edge->CallerSlot;
        Site.CallerSummaryID = Edge->CallerSummaryID;
        Site.InputGeneralization = Edge->InputGeneralization;
        if (Edge->LegacyRuntime) {
          Site.Result = CallXContextResult::LegacyRuntimeMayMutateArguments;
          Site.TargetAddress.reset();
          Site.TargetSlot.reset();
          Site.TargetValueAlternatives = {};
          Site.Missing = {};
        }
      }
      InputExpressionProofElements += Site.InputExpressionValues.size();
      Report.Contexts.push_back(std::move(Site));
    }
  };
  for (const auto &Context : Contexts) {
    if (!Context)
      continue;
    if (Depth[Context->ID] == Unreached)
      continue;
    CallXFunctionSummary Summary;
    Summary.ID = Context->ID;
    Summary.EntrySlot = Program.Med.Blocks[Context->EntryBlock].StartSlot;
    Summary.InputRegisterMask = InputRegisters[Context->EntryBlock];
    Summary.ReadsInputMemory = ReadsMemory[Context->EntryBlock];
    Summary.ReuseInputRegisterMask = Context->ObservableInputRegisters;
    Summary.ReuseReadsInputMemory = Context->ReuseReadsMemory;
    for (unsigned R = 0; R < kRegisterCount; ++R) {
      Summary.Inputs[R] = Context->Input.Registers[R].singleton();
      if (Context->Input.Registers[R].values().size() > 1)
        Summary.InputAlternatives.emplace_back(R, Context->Input.Registers[R]);
    }
    Summary.MayReturn = Context->Return.has_value();
    if (Context->Return) {
      Summary.ReturnValue = Context->Return->Registers[0].singleton();
      Summary.ReturnAlternatives = Context->Return->Registers[0];
      Summary.ReturnValueExpression = Context->Return->InputExpressions[0];
      const auto Origin = Context->Return->Origins[0].singleton();
      if (Origin.ValueKind == RegisterValue::Kind::StackAddress)
        Summary.ReturnInputExpression = std::make_pair(
            static_cast<unsigned>(Origin.Value - 1), Origin.Offset);
      if (Context->Return->Origins[0].values().size() > 1)
        for (const auto &Value : Context->Return->Origins[0].values()) {
          CallXInputExpression Expression;
          if (Value.ValueKind == RegisterValue::Kind::Constant) {
            Expression.Kind = CallXInputExpressionKind::Constant;
            Expression.Constant = Value;
          } else if (Value.ValueKind == RegisterValue::Kind::StackAddress) {
            Expression.Register = Value.Value - 1;
            Expression.Offset = Value.Offset;
          } else {
            Summary.ReturnInputAlternatives.clear();
            break;
          }
          Summary.ReturnInputAlternatives.push_back(Expression);
        }
      Summary.OutputScratchWords = Context->Return->Scratch.Values.wordCount();
      Summary.OutputNarrowScalarCells =
          Context->Return->Scratch.Values.size() - Summary.OutputScratchWords;
      Summary.OutputParameterizedWords =
          Context->Return->Postconditions.wordCount();
      Summary.OutputNarrowParameterizedFields =
          Context->Return->Postconditions.size() -
          Summary.OutputParameterizedWords;
      Summary.OutputFieldValueExpressions =
          Context->Return->Postconditions.expressionCount();
    }
    Summary.OutputMemoryCopies =
        Context->Return ? Context->Return->Postconditions.copyCount() : 0;
    Summary.OutputTaggedCases =
        Context->TaggedReturn ? Context->TaggedReturn->Cases.size() : 0;
    ReturnInputElements += Summary.OutputMemoryCopies;
    Summary.InputScratchWords = Context->Input.Scratch.Values.wordCount();
    Summary.InputNarrowScalarCells =
        Context->Input.Scratch.Values.size() - Summary.InputScratchWords;
    Summary.IsRoot = Context->IsRoot;
    Summary.GeneralizedInputs = Context->Generic;
    Summary.PreservesCallerMemory = Context->PreservesMemory;
    Summary.WritesOnlyOwnAndChildFrames = Context->WritesOnlyOwnAndChildFrames;
    Summary.MayWriteUnknownMemory = Context->Effects.Unknown;
    Summary.MayWriteCalleeFrames = Context->Effects.WritesFrames;
    for (const auto &Write : Context->Effects.Writes) {
      CallXMemoryWrite Effect;
      Effect.Size = Write.Size;
      Effect.Address = Write.Address.Value;
      Effect.Offset = Write.Address.Offset;
      if (Write.Address.ValueKind == RegisterValue::Kind::Constant)
        Effect.Base = CallXMemoryWriteBase::Absolute;
      else if (Write.Address.ValueKind == RegisterValue::Kind::UnsignedRange)
        Effect.Base = CallXMemoryWriteBase::UnsignedRange;
      else if (Write.Address.Value == kRegisterCount)
        Effect.Base = CallXMemoryWriteBase::FramePointer;
      else {
        Effect.Base = CallXMemoryWriteBase::InputRegister;
        Effect.Register = Write.Address.Value - 1;
      }
      Summary.MemoryWrites.push_back(Effect);
    }
    Summary.MinimumDepth = Depth[Context->ID];
    ReturnInputElements += Summary.ReturnInputAlternatives.size();
    // Charge the added public metadata while the private summaries still live.
    if (auto Error = retain(sizeof(Summary.OutputTaggedCases) +
                            sizeof(Summary.ReturnValueExpression) +
                            sizeof(Summary.OutputFieldValueExpressions) +
                            sizeof(Summary.ReturnInputAlternatives) +
                            Summary.ReturnInputAlternatives.capacity() *
                                sizeof(CallXInputExpression)))
      return std::move(Error);
    Report.Summaries.push_back(std::move(Summary));
    if (Context->IsRoot)
      AddSites(*Context, nullptr);
    for (const auto &Edge : Context->Calls) {
      if (auto Error = retain(sizeof(Edge.CompletedResultBinding) +
                              sizeof(Edge.CompletedOpaqueMemory) +
                              sizeof(Edge.InstantiatedTaggedOutputCases)))
        return std::move(Error);
      Report.SummaryEdges.push_back(Edge);
      if (Edge.CalleeSummaryID)
        AddSites(*Contexts[*Edge.CalleeSummaryID], &Edge);
    }
    if (Report.UnresolvedCallXSlots.size() + Report.Contexts.size() +
            Report.Summaries.size() + Report.SummaryEdges.size() +
            InputExpressions.size() + InputExpressionProofElements +
            ReturnInputElements + MemoryGuardElements +
            CapturedAddresses->size() >
        kCallXContextOutputElementBudget)
      return llvm::make_error<llvm::StringError>(
          kCallXContextOutputBudgetDiagnostic, llvm::inconvertibleErrorCode());
  }
  recoverReturnedWordTargets(
      Program, Index, ByEntry, Offsets, Successors, MayReturnFromBlock,
      [&](const MedInstruction &I) { return directGuestCallee(I); },
      Report.Contexts, Visits, RetainedBytes, PeakRetainedBytes,
      [&](CallXContextEvidence &Site, uint64_t Address) {
        classifyTarget(
            Site, RegisterValue{RegisterValue::Kind::Constant, Address}, {});
        Site.ReturnedWordTarget = true;
      });
  Report.InstructionVisits = Visits;
  Report.CheckedReplayInstructionVisits = CheckedReplayInstructionVisits;
  Report.DeferredCheckedReplays = DeferredCheckedReplays;
  Report.SummaryCacheHits = CacheHits;
  Report.PeakRetainedBytes = PeakRetainedBytes;
  Report.SpecializationBudgetExhausted = SpecializationBudgetExhausted;
  Report.ProjectedRegisters = ProjectedRegisters;
  Report.ProjectedScratchSnapshots = ProjectedScratchSnapshots;
  Report.InputDependencyVisits = DependencyVisits;
  Report.SummaryCacheEvictions = CacheEvictions;
  Report.GeneralizedPublishedSummaries = GeneralizedPublishedSummaries;
  Report.UnblockedRecursionRetries = UnblockedRecursionRetries;
  Report.EquivalentGenericReuses = EquivalentGenericReuses;
  Report.EquivalentSpecializedReuses = EquivalentSpecializedReuses;
  Report.CoveringSpecializedReuses = CoveringSpecializedReuses;
  Report.SkippedNonCallXRootSpecializations = SkippedNonCallXRoots;
  Report.SkippedConstantBranchSuccessors = SkippedConstantBranchSuccessors;
  Report.CanonicalizedFrameInputs = CanonicalizedFrameInputs;
  Report.CapturedAddresses = *CapturedAddresses;
  Report.InputExpressions = std::move(InputExpressions);
  for (const auto &Guard : InputMemoryGuards) {
    CallXInputMemoryGuard Output;
    Output.WritesCalleeFrames = Guard.WritesFrames;
    Output.WritesUnknownMemory = Guard.Unknown;
    for (const auto &Write : Guard.Writes) {
      CallXMemoryWrite Effect;
      Effect.Size = Write.Size;
      Effect.Address = Write.Address.Value;
      Effect.Offset = Write.Address.Offset;
      if (Write.Address.ValueKind == RegisterValue::Kind::Constant)
        Effect.Base = CallXMemoryWriteBase::Absolute;
      else if (Write.Address.ValueKind == RegisterValue::Kind::UnsignedRange)
        Effect.Base = CallXMemoryWriteBase::UnsignedRange;
      else if (Write.Address.Value == kRegisterCount)
        Effect.Base = CallXMemoryWriteBase::FramePointer;
      else {
        Effect.Base = CallXMemoryWriteBase::InputRegister;
        Effect.Register = Write.Address.Value - 1;
      }
      Output.Writes.push_back(Effect);
    }
    Report.InputMemoryGuards.push_back(std::move(Output));
  }
  Report.InstantiatedTargetInputExpressions =
      InstantiatedTargetInputExpressions;
  Report.InstantiatedStoredValueInputExpressions =
      InstantiatedStoredValueInputExpressions;
  Report.InstantiatedReturnInputExpressions =
      InstantiatedReturnInputExpressions;
  Report.ReturnReachabilityVisits = ReturnReachabilityVisits;
  return Report;
}

} // namespace

llvm::Expected<CallXContextReport>
recoverCallXContexts(const SBFProgram &Program,
                     const CallXContextOptions &Options) {
  if (Options.AssumeValidContiguousInput &&
      (hasFeature(Program.ActiveRuntimeFeatures,
                  RuntimeFeature::VirtualAddressSpaceAdjustments) ||
       hasFeature(Program.ActiveRuntimeFeatures,
                  RuntimeFeature::AccountDataDirectMapping) ||
       hasFeature(Program.ActiveRuntimeFeatures,
                  RuntimeFeature::DirectAccountPointers)))
    return llvm::make_error<llvm::StringError>(
        "contiguous serialized input contract does not support adjusted "
        "mappings or the account pointer trailer",
        llvm::inconvertibleErrorCode());
  return ContextFlow(Program, Options).run();
}

} // namespace neverd::sbf

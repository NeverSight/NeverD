//===- SBFCallXMemoryEffects.cpp - Parametric scratch writes --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Composes argument-relative write intervals and applies them to caller facts.
/// The analysis may forget bytes between writes, but never assumes a pointer
/// from account memory or an opaque call is disjoint from a caller's frame.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXMemoryEffects.h"

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/runtime/SBFVMConfig.h"
#include "neverd/support/WideInteger.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <optional>
#include <utility>

namespace neverd::sbf::callx_detail {
namespace {

struct AutomaticFrameWrites {
  int64_t Begin;
  int64_t DirectEnd;
  int64_t TransitiveEnd;

  // Half-open intervals. A relative endpoint that cannot be represented
  // gives no disjointness proof.
  bool mayOverlap(int64_t Offset, uint64_t Size) const {
    int64_t End;
    return Size > static_cast<uint64_t>(INT64_MAX) ||
           llvm::AddOverflow(Offset, static_cast<int64_t>(Size), End) ||
           (Offset < TransitiveEnd && Begin < End);
  }
};

std::optional<AutomaticFrameWrites>
automaticFrameWrites(const SBFProgram &Program) {
  const auto Translation =
      frameTranslationLimit(Program.Low.TheVersion, Program.Config);
  if (!Translation)
    return std::nullopt;
  const auto Frame = static_cast<int64_t>(Program.Config.StackFrameSize);
  const auto Depth = static_cast<int64_t>(*Translation);
  // A collapsed local write lies within [-Frame, Depth+Frame). Its owner
  // can itself be a descendant at any displacement up to Depth.
  return AutomaticFrameWrites{-Frame, Depth + Frame, 2 * Depth + Frame};
}

bool admitsPostconditionValue(const RegisterValue &Address, uint64_t Size) {
  int64_t End;
  return ((Address.ValueKind == RegisterValue::Kind::StackAddress ||
           Address.ValueKind == RegisterValue::Kind::SymbolicAddress) &&
          !llvm::AddOverflow(Address.Offset, static_cast<int64_t>(Size),
                             End)) ||
         (Address.ValueKind == RegisterValue::Kind::Constant &&
          isScratchRange(Address.Value, Size));
}

RegisterValue substituteMemoryAddress(const RegisterValue &Origin,
                                      const RegisterState &Entry,
                                      const SBFProgram &Program) {
  if (Origin.ValueKind == RegisterValue::Kind::StackAddress &&
      Entry[Origin.Value - 1].ValueKind == RegisterValue::Kind::UnsignedRange)
    return offsetMemoryAccess(Entry[Origin.Value - 1], Origin.Offset);
  return substituteOrigin(Origin, Entry, Program);
}

} // namespace

void restoreTaggedValues(
    const StoredRegisterMemory &Selected,
    llvm::ArrayRef<std::pair<RegisterValue, unsigned>> GuardedLoads,
    StoredRegisterMemory &Values, StoredRegisterMemory &Origins,
    std::optional<std::pair<RegisterValue, unsigned>> ForwardedLoad) {
  Values.refineCapturedRanges(Selected);
  for (const auto &[Address, Width] : GuardedLoads)
    if (!Selected.readValues(Address, Width).unknown())
      Values.includeCells(
          Selected, [&](const RegisterValue &Cell) { return Cell == Address; },
          true);
  Values.includeCells(Selected, [](const RegisterValue &) { return true; });
  // A later sibling in the same overlay can evict an earlier word. Check
  // after the complete overlay and retain only caller-independent literals.
  if (!ForwardedLoad)
    return;
  const auto &[Address, Width] = *ForwardedLoad;
  if (!Values.readValues(Address, Width).unknown())
    return;
  const auto &Word = Selected.readValues(Address, Width);
  const auto Literals = Word.values();
  if (Literals.empty() || !llvm::all_of(Literals, [](RegisterValue V) {
        return V.ValueKind == RegisterValue::Kind::Constant && V.Offset == 0;
      }))
    return;
  // The finite set is sorted and unique. A dense set and its interval
  // describe exactly the same word; the interval needs only one replay
  // input. Keep holes in a sparse set and keep a singleton literal exact.
  const uint64_t First = Literals.front().Value;
  const uint64_t Last = Literals.back().Value;
  if (Literals.size() > 1 && Last - First == Literals.size() - 1)
    Origins.writeValues(Address, unsignedRangeValue({First, Last}), Width);
  else
    Origins.writeValues(Address, Word, Width);
}

RegisterState symbolicInputs() {
  RegisterState Origins{};
  for (unsigned R = 0; R < kRegisterCount; ++R)
    Origins[R] = {RegisterValue::Kind::StackAddress, R + 1, 0};
  return Origins;
}

RegisterValue substituteOrigin(const RegisterValue &Origin,
                               const RegisterState &Entry,
                               const SBFProgram &Program) {
  if (Origin.ValueKind == RegisterValue::Kind::Constant ||
      Origin.ValueKind == RegisterValue::Kind::UnsignedRange ||
      Origin.ValueKind == RegisterValue::Kind::SymbolicAddress)
    return Origin;
  if (Origin.ValueKind != RegisterValue::Kind::StackAddress)
    return {};
  RegisterState Value{};
  Value[0] = Entry[Origin.Value - 1];
  MedInstruction Add;
  Add.Op = Operation::Add;
  Add.Form = OperandForm::DstImm;
  Add.Width = kDoubleWordBitWidth;
  Add.Immediate = std::bit_cast<uint64_t>(Origin.Offset);
  Add.Semantics.Immediate = ImmediateExtension::Full64;
  Add.Semantics.WritesDestination = true;
  applyRegisterTransfer(Add, Value, Program.ExecutableImage);
  return Value[0];
}

ProvenValueSet
substituteOrigins(const ProvenValueSet &Origins,
                  const std::array<ProvenValueSet, kRegisterCount> &Entry,
                  const SBFProgram &Program) {
  std::optional<ProvenValueSet> Result;
  for (const auto &Origin : Origins.values()) {
    std::optional<ProvenValueSet> Substituted;
    if (Origin.ValueKind == RegisterValue::Kind::Constant ||
        Origin.ValueKind == RegisterValue::Kind::UnsignedRange ||
        Origin.ValueKind == RegisterValue::Kind::SymbolicAddress) {
      Substituted = Origin;
    } else if (Origin.ValueKind == RegisterValue::Kind::StackAddress) {
      for (const auto &Value : Entry[Origin.Value - 1].values()) {
        RegisterState Actual{};
        Actual[Origin.Value - 1] = Value;
        const auto Alternative = substituteOrigin(Origin, Actual, Program);
        if (!Substituted)
          Substituted = Alternative;
        else
          Substituted->join(Alternative);
      }
    }
    if (!Result)
      Result = Substituted.value_or(ProvenValueSet{});
    else
      Result->join(Substituted.value_or(ProvenValueSet{}));
  }
  return Result.value_or(ProvenValueSet{});
}

bool mayWriteWindow(const ProvenValueSet &Bases, int64_t Offset, uint64_t Size,
                    const StoredRegisterMemory &Facts, uint64_t WindowStart,
                    uint64_t WindowEnd) {
  if (!Size)
    return false;
  if (Bases.unknown())
    return true;
  for (const auto &Base : Bases.values()) {
    // Formal StackAddress names 1..11 are entry registers, not VM frame
    // addresses. A bound frame coordinate can be translated when the caller
    // has a different stack depth, especially with manual frames. Bound its
    // anchor by the entire stack VM region before testing disjointness; the
    // nominal coordinate alone can lie below the region after a call.
    if (Base.ValueKind == RegisterValue::Kind::StackAddress) {
      if (Base.Value <= kRegisterCount)
        return true;
      using Wide = WideInt;
      const Wide Delta = Wide(Base.Offset) + Wide(Offset);
      // The same automatic-frame translation used by typed scratch applies
      // to a bound frame coordinate, even after caller rebasing moves the
      // nominal address below the stack region. A formal name has no anchor.
      Wide Lower, Upper;
      if (const auto Bound = Facts.frameTranslationBound()) {
        Lower = Wide(Base.Value) + Delta;
        Upper = Lower + Wide(*Bound) + Wide(Size - 1);
      } else {
        if (Base.Value < kStackStart ||
            Base.Value >= kStackStart + kMemoryRegionSize)
          return true;
        Lower = Wide(kStackStart) + Delta;
        Upper =
            Wide(kStackStart + kMemoryRegionSize - 1) + Delta + Wide(Size - 1);
      }
      if (Lower < 0 || Upper > Wide(UINT64_MAX))
        return true;
      if (Lower < Wide(WindowEnd) && Upper >= Wide(WindowStart))
        return true;
      continue;
    }
    auto Range = Facts.valueRange(Base);
    if (!Range || Range->Lower > Range->Upper)
      return true;
    const uint64_t Delta = static_cast<uint64_t>(Offset);
    if (Offset >= 0) {
      if (Range->Upper > UINT64_MAX - Delta)
        return true;
    } else if (Range->Lower < uint64_t{0} - Delta) {
      return true;
    }
    const uint64_t Lower = Range->Lower + Delta;
    const uint64_t Upper = Range->Upper + Delta;
    if (Size - 1 > UINT64_MAX - Upper)
      return true;
    if (Lower < WindowEnd && Upper + Size - 1 >= WindowStart)
      return true;
  }
  return false;
}

bool mayWriteInputRegion(const ProvenValueSet &Bases, int64_t Offset,
                         uint64_t Size, const StoredRegisterMemory &Facts) {
  return mayWriteWindow(Bases, Offset, Size, Facts, kInputStart,
                        kInputStart + kMemoryRegionSize);
}

bool mayWriteInputCountWord(const ProvenValueSet &Bases, int64_t Offset,
                            uint64_t Size, const StoredRegisterMemory &Facts) {
  return mayWriteWindow(Bases, Offset, Size, Facts, kInputStart,
                        kInputStart + sizeof(uint64_t));
}

bool mayWriteHeapRegion(const ProvenValueSet &Bases, int64_t Offset,
                        uint64_t Size, const StoredRegisterMemory &Facts) {
  return mayWriteWindow(Bases, Offset, Size, Facts, kHeapStart,
                        kHeapStart + kMemoryRegionSize);
}

bool mayWriteCompletedAccountArray(const ProvenValueSet &Bases, int64_t Offset,
                                   uint64_t Size,
                                   const ProvenValueSet &ArrayBases,
                                   const ProvenValueSet &Counts,
                                   const StoredRegisterMemory &Facts) {
  if (!Size)
    return false;
  if (Counts.unknown())
    return true;
  uint64_t MaxCount = 0;
  for (const auto &Count : Counts.values()) {
    const auto Range = Facts.valueRange(Count);
    if (!Range || Range->Lower > Range->Upper ||
        Range->Upper > kMaxInstructionAccountCount)
      return true;
    MaxCount = std::max(MaxCount, Range->Upper);
  }
  if (!MaxCount)
    return false;
  if (ArrayBases.unknown())
    return true;
  constexpr uint64_t RecordBytes = 48;
  const uint64_t Extent = RecordBytes * MaxCount;
  for (const auto &Base : ArrayBases.values()) {
    const auto Range = Facts.valueRange(Base);
    if (!Range || Range->Lower > Range->Upper ||
        Range->Upper > UINT64_MAX - Extent ||
        mayWriteWindow(Bases, Offset, Size, Facts, Range->Lower,
                       Range->Upper + Extent))
      return true;
  }
  return false;
}

void MemoryEffects::addWrite(RegisterValue Address, uint64_t Size,
                             const SBFProgram &Program,
                             const SymbolicAddressSpace *Addresses) {
  if (Unknown || Size == 0)
    return;
  if (Address.ValueKind == RegisterValue::Kind::SymbolicAddress) {
    const auto Bounds = addressValueRange(Address, Addresses);
    Address = Bounds ? unsignedRangeValue(*Bounds) : RegisterValue{};
  }
  if (Address.ValueKind == RegisterValue::Kind::UnsignedRange) {
    const auto Bounds = *addressValueRange(Address);
    auto Range = llvm::ConstantRange::getNonEmpty(
        llvm::APInt(64, Bounds.Lower), llvm::APInt(64, Bounds.Upper + 1));
    if (Size > 1)
      Range = Range.add(
          llvm::ConstantRange(llvm::APInt(64, 0), llvm::APInt(64, Size)));
    for (auto &Write : Writes)
      if (Write.Address.ValueKind == RegisterValue::Kind::UnsignedRange) {
        const auto Previous = *addressValueRange(Write.Address);
        Range = Range.unionWith(llvm::ConstantRange::getNonEmpty(
            llvm::APInt(64, Previous.Lower),
            llvm::APInt(64, Previous.Upper + 1)));
        Write.Address =
            unsignedRangeValue({Range.getLower().getZExtValue(),
                                Range.getUpper().getZExtValue() - 1});
        Write.Size = 1;
        if (Range.isFullSet()) {
          Unknown = true;
          Writes.clear();
        }
        return;
      }
    if (Range.isFullSet()) {
      Unknown = true;
      Writes.clear();
    } else {
      Writes.push_back(
          {unsignedRangeValue({Range.getLower().getZExtValue(),
                               Range.getUpper().getZExtValue() - 1}),
           1});
    }
    return;
  }
  const bool Absolute = Address.ValueKind == RegisterValue::Kind::Constant;
  if (!Absolute && Address.ValueKind != RegisterValue::Kind::StackAddress) {
    Unknown = true;
    Writes.clear();
    return;
  }
  int64_t End = 0;
  if ((Absolute &&
       Size > std::numeric_limits<uint64_t>::max() - Address.Value) ||
      (!Absolute &&
       (Size > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        llvm::AddOverflow(Address.Offset, static_cast<int64_t>(Size), End)))) {
    Unknown = true;
    Writes.clear();
    return;
  }
  if (Address.ValueKind == RegisterValue::Kind::StackAddress &&
      Address.Value == kRegisterCount) {
    const auto Frame = automaticFrameWrites(Program);
    if (Frame && Frame->Begin <= Address.Offset && End <= Frame->DirectEnd) {
      WritesFrames = true;
      return;
    }
  }
  if (Absolute) {
    const auto Region = [](uint64_t Begin,
                           uint64_t Last) -> std::optional<uint64_t> {
      const uint64_t Number = Begin / kMemoryRegionSize;
      if (Number > kInputStart / kMemoryRegionSize ||
          (Last - 1) / kMemoryRegionSize != Number)
        return std::nullopt;
      return Number;
    };
    const auto Number = Region(Address.Value, Address.Value + Size);
    const bool Global = !Number || llvm::any_of(Writes, [&](const auto &Write) {
      return Write.Address.ValueKind == RegisterValue::Kind::Constant &&
             !Region(Write.Address.Value, Write.Address.Value + Write.Size);
    });
    uint64_t Begin = Address.Value;
    uint64_t Last = Address.Value + Size;
    std::optional<size_t> First;
    for (size_t I = 0; I < Writes.size();) {
      const auto &Write = Writes[I];
      if (Write.Address.ValueKind != RegisterValue::Kind::Constant ||
          (!Global && Region(Write.Address.Value,
                             Write.Address.Value + Write.Size) != Number)) {
        ++I;
        continue;
      }
      Begin = std::min(Begin, Write.Address.Value);
      Last = std::max(Last, Write.Address.Value + Write.Size);
      if (!First) {
        First = I++;
      } else {
        Writes.erase(Writes.begin() + I);
      }
    }
    if (Last - Begin >
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      Unknown = true;
      Writes.clear();
    } else if (First) {
      Writes[*First] = {{RegisterValue::Kind::Constant, Begin, 0},
                        Last - Begin};
    } else {
      Writes.push_back({Address, Size});
    }
    return;
  }
  for (auto &Write : Writes) {
    if (Write.Address.ValueKind != Address.ValueKind ||
        Write.Address.Value != Address.Value)
      continue;
    const int64_t Last =
        std::max(Write.Address.Offset + static_cast<int64_t>(Write.Size), End);
    Write.Address.Offset = std::min(Write.Address.Offset, Address.Offset);
    // Use unsigned subtraction: a conservative interval can span zero.
    Write.Size = static_cast<uint64_t>(Last) -
                 static_cast<uint64_t>(Write.Address.Offset);
    if (Write.Size >
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      Unknown = true;
      Writes.clear();
    }
    return;
  }
  Writes.push_back({Address, Size});
}

void MemoryEffects::include(const MemoryEffects &Callee,
                            const RegisterState &Entry,
                            const SBFProgram &Program,
                            const SymbolicAddressSpace *Addresses) {
  if (Callee.Unknown) {
    Unknown = true;
    Writes.clear();
    return;
  }
  WritesFrames |= Callee.WritesFrames;
  for (const auto &Write : Callee.Writes)
    addWrite(substituteMemoryAddress(Write.Address, Entry, Program), Write.Size,
             Program, Addresses);
}

bool MemoryEffects::invalidatesEntryFrame(const RegisterValue &Address,
                                          uint64_t Size,
                                          const SBFProgram &Program) const {
  if (!WritesFrames || Address.ValueKind != RegisterValue::Kind::StackAddress ||
      Address.Value != kRegisterCount)
    return false;
  const auto Frame = automaticFrameWrites(Program);
  return !Frame || Frame->mayOverlap(Address.Offset, Size);
}

bool MemoryEffects::invalidate(
    ScratchState &Scratch,
    const std::array<ProvenValueSet, kRegisterCount> &Entry,
    const SBFProgram &Program) const {
  if (Unknown) {
    Scratch.clear();
    return false;
  }
  // Descriptor bytes do not have coordinate tags; preserve only typed values
  // when applying a symbolic footprint across a call.
  Scratch.Memory.clear();
  if (WritesFrames) {
    const auto Frame = Entry[kFramePointerRegister].singleton();
    const auto FP = effectiveAddress(Frame, 0);
    if (!FP || Frame.ValueKind != RegisterValue::Kind::StackAddress ||
        *FP < Program.Config.StackFrameSize) {
      Scratch.clear();
      return false;
    }
    const auto Bounds = automaticFrameWrites(Program);
    if (!Bounds) {
      Scratch.clear();
      return false;
    }
    Scratch.Values.invalidate(*FP - Program.Config.StackFrameSize,
                              Bounds->TransitiveEnd - Bounds->Begin,
                              MemoryCoordinate::FrameRelative);
  }
  RegisterState Actual{};
  for (unsigned R = 0; R < kRegisterCount; ++R)
    Actual[R] = Entry[R].singleton();
  for (const auto &Write : Writes) {
    const auto Values =
        Write.Address.ValueKind == RegisterValue::Kind::StackAddress
            ? Entry[Write.Address.Value - 1].values()
            : llvm::ArrayRef<RegisterValue>(Write.Address);
    if (Values.empty()) {
      Scratch.clear();
      return false;
    }
    for (const auto &Value : Values) {
      auto Registers = Actual;
      if (Write.Address.ValueKind == RegisterValue::Kind::StackAddress)
        Registers[Write.Address.Value - 1] = Value;
      const auto Address =
          substituteMemoryAddress(Write.Address, Registers, Program);
      const auto Number = effectiveAddress(Address, 0);
      if (Address.ValueKind == RegisterValue::Kind::UnsignedRange ||
          Address.ValueKind == RegisterValue::Kind::SymbolicAddress) {
        Scratch.Values.invalidate(Address, Write.Size);
        continue;
      }
      if (!Number) {
        Scratch.clear();
        return false;
      }
      Scratch.Values.invalidate(*Number, Write.Size,
                                Address.ValueKind ==
                                        RegisterValue::Kind::StackAddress
                                    ? MemoryCoordinate::FrameRelative
                                    : MemoryCoordinate::Absolute);
    }
  }
  return true;
}

void MemoryPostconditions::invalidate(const RegisterValue &Address,
                                      uint64_t Size, const SBFProgram *Program,
                                      const SymbolicAddressSpace *Addresses) {
  if (Size == 0)
    return;
  const bool Absolute = Address.ValueKind == RegisterValue::Kind::Constant;
  const bool Affine = Address.ValueKind == RegisterValue::Kind::StackAddress ||
                      Address.ValueKind == RegisterValue::Kind::SymbolicAddress;
  int64_t End = 0;
  if ((Absolute &&
       Size > std::numeric_limits<uint64_t>::max() - Address.Value) ||
      (!Absolute && !Affine &&
       Address.ValueKind != RegisterValue::Kind::UnsignedRange) ||
      (Affine &&
       (Size > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        llvm::AddOverflow(Address.Offset, static_cast<int64_t>(Size), End)))) {
    clear();
    return;
  }
  const auto WriteRange = unsignedValueRange(Address, Addresses);
  const auto OutsideCurrentFrame = [&](const RegisterValue &Cell,
                                       uint64_t Width) {
    // The verifier keeps a fixed-frame function's own frame in the stack VM
    // region. Other formal pointers have no such guarantee, and even an r10
    // displacement outside that frame can reach another region.
    if (!Program || !WriteRange || WriteRange->Lower > WriteRange->Upper ||
        Size - 1 > UINT64_MAX - WriteRange->Upper ||
        versionHasFeature(Program->Low.TheVersion,
                          VersionFeature::ManualStackFrames) ||
        Cell.ValueKind != RegisterValue::Kind::StackAddress ||
        Cell.Value != kRegisterCount || Cell.Offset >= 0 ||
        Cell.Offset < -static_cast<int64_t>(Program->Config.StackFrameSize) ||
        Width > static_cast<uint64_t>(-Cell.Offset))
      return false;
    return WriteRange->Lower >= kStackStart + kMemoryRegionSize ||
           WriteRange->Upper + Size - 1 < kStackStart;
  };
  llvm::erase_if(Copies, [&](const InputCopy &Copy) {
    const auto &Other = Copy.Destination;
    if (OutsideCurrentFrame(Other, Copy.Size))
      return false;
    if (Other.ValueKind != Address.ValueKind)
      return true;
    if (Absolute)
      return Other.Value < Address.Value + Size &&
             Address.Value < Other.Value + Copy.Size;
    return Other.Value != Address.Value ||
           (Other.Offset < End &&
            Address.Offset < Other.Offset + static_cast<int64_t>(Copy.Size));
  });
  std::erase_if(Values, [&](const auto &Cell) {
    const auto &[Kind, Base, Offset, Width] = Cell.first;
    if (OutsideCurrentFrame({Kind, Base, Offset}, Width))
      return false;
    // Independent formal names prove no separation of the actual pointers.
    if (Kind != Address.ValueKind)
      return true;
    if (Absolute)
      return Base < Address.Value + Size && Address.Value < Base + Width;
    return Base != Address.Value ||
           (Offset < End &&
            Address.Offset < Offset + static_cast<int64_t>(Width));
  });
}

void MemoryPostconditions::store(const RegisterValue &Address, uint64_t Size,
                                 const ProvenValueSet &Value,
                                 const SBFProgram *Program,
                                 const SymbolicAddressSpace *Addresses) {
  invalidate(Address, Size, Program, Addresses);
  const auto Stored = truncateStoredValue(Value, Size);
  if (!Stored.unknown() && admitsPostconditionValue(Address, Size) &&
      std::all_of(Stored.values().begin(), Stored.values().end(),
                  [](const auto &Alternative) {
                    return Alternative.ValueKind ==
                               RegisterValue::Kind::Constant ||
                           Alternative.ValueKind ==
                               RegisterValue::Kind::StackAddress ||
                           Alternative.ValueKind ==
                               RegisterValue::Kind::UnsignedRange ||
                           Alternative.ValueKind ==
                               RegisterValue::Kind::SymbolicAddress;
                  }))
    Values[{Address.ValueKind, Address.Value, Address.Offset, Size}] = Stored;
}

ProvenValueSet MemoryPostconditions::read(const RegisterValue &Address,
                                          uint64_t ByteWidth) const {
  const auto Found = Values.find(
      {Address.ValueKind, Address.Value, Address.Offset, ByteWidth});
  if (Found == Values.end())
    return {};
  const auto *Origins = std::get_if<ProvenValueSet>(&Found->second);
  return Origins ? *Origins : ProvenValueSet{};
}

void MemoryPostconditions::storeExpression(
    const RegisterValue &Address, size_t Expression, const SBFProgram *Program,
    const SymbolicAddressSpace *Addresses) {
  invalidate(Address, sizeof(uint64_t), Program, Addresses);
  if (admitsPostconditionValue(Address, sizeof(uint64_t)))
    Values[{Address.ValueKind, Address.Value, Address.Offset,
            sizeof(uint64_t)}] = Expression;
}

std::optional<size_t>
MemoryPostconditions::readExpression(const RegisterValue &Address) const {
  const auto Found = Values.find(
      {Address.ValueKind, Address.Value, Address.Offset, sizeof(uint64_t)});
  if (Found == Values.end())
    return std::nullopt;
  const auto *Expression = std::get_if<size_t>(&Found->second);
  return Expression ? std::optional<size_t>(*Expression) : std::nullopt;
}

void MemoryPostconditions::discardExpressions() {
  std::erase_if(Values, [](const auto &Cell) {
    return std::holds_alternative<size_t>(Cell.second);
  });
}

size_t MemoryPostconditions::expressionCount() const {
  return llvm::count_if(Values, [](const auto &Cell) {
    return std::holds_alternative<size_t>(Cell.second);
  });
}

void MemoryPostconditions::visitValues(
    llvm::function_ref<void(const RegisterValue &, const ProvenValueSet &,
                            std::optional<size_t>)>
        Visit) const {
  const ProvenValueSet Unknown;
  for (const auto &[Cell, Value] : Values) {
    const auto &[Kind, Base, Offset, Width] = Cell;
    if (Width != sizeof(uint64_t))
      continue;
    if (const auto *Origins = std::get_if<ProvenValueSet>(&Value))
      Visit({Kind, Base, Offset}, *Origins, std::nullopt);
    else
      Visit({Kind, Base, Offset}, Unknown, std::get<size_t>(Value));
  }
}

void MemoryPostconditions::visitScalarValues(
    llvm::function_ref<void(const RegisterValue &, unsigned,
                            const ProvenValueSet &)>
        Visit) const {
  for (const auto &[Cell, Value] : Values) {
    const auto &[Kind, Base, Offset, Width] = Cell;
    if (const auto *Origins = std::get_if<ProvenValueSet>(&Value))
      Visit({Kind, Base, Offset}, Width, *Origins);
  }
}

void MemoryPostconditions::copyFrom(const RegisterValue &Source,
                                    const RegisterValue &Destination,
                                    uint64_t Size, const SBFProgram &Program) {
  std::vector<std::tuple<RegisterValue, uint64_t, StoredValue>> Copied;
  for (const auto &[Cell, Value] : Values) {
    const auto &[Kind, Base, Offset, Width] = Cell;
    if (Kind != Source.ValueKind ||
        (Kind != RegisterValue::Kind::Constant && Base != Source.Value))
      continue;
    const uint64_t Delta = Kind == RegisterValue::Kind::Constant
                               ? Base - Source.Value
                               : static_cast<uint64_t>(Offset) -
                                     static_cast<uint64_t>(Source.Offset);
    if (Delta >= Size || Width > Size - Delta || Delta > INT64_MAX)
      continue;
    RegisterState Registers{};
    Registers[0] = Destination;
    Copied.emplace_back(substituteOrigin({RegisterValue::Kind::StackAddress, 1,
                                          static_cast<int64_t>(Delta)},
                                         Registers, Program),
                        Width, Value);
  }
  invalidate(Destination, Size, &Program);
  for (const auto &[Address, Width, Value] : Copied)
    if (Address.ValueKind == RegisterValue::Kind::Constant ||
        Address.ValueKind == RegisterValue::Kind::StackAddress ||
        Address.ValueKind == RegisterValue::Kind::SymbolicAddress)
      Values[{Address.ValueKind, Address.Value, Address.Offset, Width}] = Value;
}

void MemoryPostconditions::recordInputCopy(const RegisterValue &Source,
                                           const RegisterValue &Destination,
                                           uint64_t Size,
                                           const MemoryEffects &Before) {
  const auto ValidAddress = [Size](const RegisterValue &Address) {
    if (Address.ValueKind == RegisterValue::Kind::Constant)
      return Size <= UINT64_MAX - Address.Value;
    int64_t End;
    return (Address.ValueKind == RegisterValue::Kind::StackAddress ||
            Address.ValueKind == RegisterValue::Kind::SymbolicAddress) &&
           Size <= static_cast<uint64_t>(INT64_MAX) &&
           !llvm::AddOverflow(Address.Offset, static_cast<int64_t>(Size), End);
  };
  if (Before.Unknown || Size == 0 || Size > kMaxModeledScratchBytes ||
      !ValidAddress(Source) || !ValidAddress(Destination))
    return;
  const InputCopy Copy{Source, Destination, Size, Before};
  if (std::find(Copies.begin(), Copies.end(), Copy) == Copies.end())
    Copies.push_back(Copy);
}

void MemoryPostconditions::meet(const MemoryPostconditions &Other,
                                ExpressionJoin MergeExpression) {
  llvm::erase_if(Copies, [&](const InputCopy &Copy) {
    return std::find(Other.Copies.begin(), Other.Copies.end(), Copy) ==
           Other.Copies.end();
  });
  for (auto It = Values.begin(); It != Values.end();) {
    const auto Found = Other.Values.find(It->first);
    bool Keep = Found != Other.Values.end() &&
                It->second.index() == Found->second.index();
    if (Keep) {
      if (auto *Origins = std::get_if<ProvenValueSet>(&It->second)) {
        Origins->join(std::get<ProvenValueSet>(Found->second));
        Keep = !Origins->unknown();
      } else {
        Keep = It->second == Found->second;
      }
    }
    if (!Keep && MergeExpression && Found != Other.Values.end() &&
        (std::holds_alternative<size_t>(It->second) ||
         std::holds_alternative<size_t>(Found->second))) {
      const auto *Left = std::get_if<ProvenValueSet>(&It->second);
      const auto *Right = std::get_if<ProvenValueSet>(&Found->second);
      const auto Combined = MergeExpression(
          Left ? *Left : ProvenValueSet{},
          Left ? std::nullopt : std::optional(std::get<size_t>(It->second)),
          Right ? *Right : ProvenValueSet{},
          Right ? std::nullopt
                : std::optional(std::get<size_t>(Found->second)));
      if (Combined) {
        It->second = *Combined;
        Keep = true;
      }
    }
    if (!Keep)
      It = Values.erase(It);
    else
      ++It;
  }
}

void MemoryPostconditions::invalidate(const MemoryEffects &Effects,
                                      const RegisterState &Entry,
                                      const SBFProgram &Program) {
  if (Effects.Unknown) {
    clear();
    return;
  }
  if (Effects.WritesFrames) {
    const auto &Frame = Entry[kFramePointerRegister];
    const auto Bounds = automaticFrameWrites(Program);
    const auto MayOverlap = [&](const RegisterValue &Address, uint64_t Size) {
      if (!Bounds || Frame.ValueKind != RegisterValue::Kind::StackAddress ||
          Address.ValueKind != Frame.ValueKind || Address.Value != Frame.Value)
        return true;
      int64_t Relative;
      return llvm::SubOverflow(Address.Offset, Frame.Offset, Relative) ||
             Bounds->mayOverlap(Relative, Size);
    };
    llvm::erase_if(Copies, [&](const InputCopy &Copy) {
      return MayOverlap(Copy.Destination, Copy.Size);
    });
    std::erase_if(Values, [&](const auto &Cell) {
      const auto &[Kind, Base, Offset, Width] = Cell.first;
      return MayOverlap({Kind, Base, Offset}, Width);
    });
  }
  for (const auto &Write : Effects.Writes)
    invalidate(substituteMemoryAddress(Write.Address, Entry, Program),
               Write.Size, &Program);
}

void MemoryPostconditions::include(
    const MemoryPostconditions &Callee,
    const std::array<ProvenValueSet, kRegisterCount> &Entry,
    const SBFProgram &Program, const MemoryEffects *Before,
    const SymbolicAddressSpace *Addresses) {
  for (const auto &Copy : Callee.Copies) {
    RegisterState Actual{};
    for (unsigned R = 0; R < kRegisterCount; ++R)
      Actual[R] = Entry[R].singleton();
    MemoryEffects Guard = Before ? *Before : MemoryEffects{};
    Guard.include(Copy.Before, Actual, Program, Addresses);
    recordInputCopy(
        substituteOrigins(Copy.Source, Entry, Program).singleton(),
        substituteOrigins(Copy.Destination, Entry, Program).singleton(),
        Copy.Size, Guard);
  }
  for (const auto &[Cell, Value] : Callee.Values) {
    const auto &[Kind, Base, Offset, Width] = Cell;
    const RegisterValue Address{Kind, Base, Offset};
    const auto Destination =
        substituteOrigins(Address, Entry, Program).singleton();
    if (const auto *Origins = std::get_if<ProvenValueSet>(&Value))
      store(Destination, Width, substituteOrigins(*Origins, Entry, Program),
            &Program, Addresses);
    else
      storeExpression(Destination, std::get<size_t>(Value), &Program,
                      Addresses);
  }
}

static size_t applyStoredScalar(ScratchState &Scratch,
                                const RegisterValue &Address,
                                const ProvenValueSet &Stored,
                                const SBFProgram &Program, uint64_t Width) {
  if (Address.ValueKind == RegisterValue::Kind::Unknown || Stored.unknown())
    return 0;
  MedInstruction Store;
  Store.Op = Operation::Store;
  Store.Form = OperandForm::StoreReg;
  Store.Dst = 0;
  Store.Src = 1;
  Store.Width = Store.Semantics.MemoryWidth = Width * kBitsPerByte;
  std::optional<ScratchState> Output;
  for (const auto &Alternative : Stored.values()) {
    MachineState State;
    State.Scratch = Scratch;
    State.Registers[Store.Dst] = Address;
    State.Registers[Store.Src] = Alternative;
    applyTransfer(Store, State, Program.ExecutableImage,
                  ScratchLoadPolicy::ProvenValues);
    if (!Output)
      Output = std::move(State.Scratch);
    else {
      Output->Memory.meet(State.Scratch.Memory);
      Output->Values.joinValues(State.Scratch.Values);
    }
  }
  Scratch = std::move(*Output);
  return !Scratch.Values.readValues(Address, Width).unknown();
}

size_t applyStoredWord(ScratchState &Scratch, const RegisterValue &Address,
                       const ProvenValueSet &Stored,
                       const SBFProgram &Program) {
  return applyStoredScalar(Scratch, Address, Stored, Program, sizeof(uint64_t));
}

size_t MemoryPostconditions::apply(
    ScratchState &Scratch,
    const std::array<ProvenValueSet, kRegisterCount> &Entry,
    const SBFProgram &Program, const ScratchState *EntryScratch) const {
  if (EntryScratch)
    for (const auto &Copy : Copies) {
      ScratchState Source = *EntryScratch;
      Copy.Before.invalidate(Source, Entry, Program);
      const auto From =
          substituteOrigins(Copy.Source, Entry, Program).singleton();
      const auto To =
          substituteOrigins(Copy.Destination, Entry, Program).singleton();
      if (memoryAddress(From) && memoryAddress(To)) {
        const auto Destination = memoryAddress(To);
        if (Scratch.Values.canModelRange(*Destination, Copy.Size))
          Scratch.Values.copyFrom(Source.Values, From, To, Copy.Size);
        else {
          Scratch.clear();
        }
      }
    }
  size_t Applied = 0;
  for (const auto &[Cell, Value] : Values) {
    const auto &[Kind, Base, Offset, Width] = Cell;
    const auto Address =
        substituteOrigins(RegisterValue{Kind, Base, Offset}, Entry, Program)
            .singleton();
    const auto *Origins = std::get_if<ProvenValueSet>(&Value);
    if (Origins) {
      Applied += applyStoredScalar(Scratch, Address,
                                   substituteOrigins(*Origins, Entry, Program),
                                   Program, Width);
    }
  }
  return Applied;
}

void MemoryPostconditions::transformSymbols(
    llvm::function_ref<RegisterValue(RegisterValue)> Map) {
  llvm::erase_if(Copies, [&](InputCopy &Copy) {
    if (Copy.Source.ValueKind == RegisterValue::Kind::SymbolicAddress)
      Copy.Source = Map(Copy.Source);
    if (Copy.Destination.ValueKind == RegisterValue::Kind::SymbolicAddress)
      Copy.Destination = Map(Copy.Destination);
    return (Copy.Source.ValueKind != RegisterValue::Kind::Constant &&
            Copy.Source.ValueKind != RegisterValue::Kind::StackAddress &&
            Copy.Source.ValueKind != RegisterValue::Kind::SymbolicAddress) ||
           (Copy.Destination.ValueKind != RegisterValue::Kind::Constant &&
            Copy.Destination.ValueKind != RegisterValue::Kind::StackAddress &&
            Copy.Destination.ValueKind != RegisterValue::Kind::SymbolicAddress);
  });
  decltype(Values) Transformed;
  for (const auto &[Cell, Value] : Values) {
    const auto &[Kind, Base, Offset, Width] = Cell;
    RegisterValue Address{Kind, Base, Offset};
    if (Kind == RegisterValue::Kind::SymbolicAddress)
      Address = Map(Address);
    if (Address.ValueKind != RegisterValue::Kind::Constant &&
        Address.ValueKind != RegisterValue::Kind::StackAddress &&
        Address.ValueKind != RegisterValue::Kind::SymbolicAddress)
      continue;
    if (const auto *Expression = std::get_if<size_t>(&Value)) {
      Transformed[{Address.ValueKind, Address.Value, Address.Offset, Width}] =
          *Expression;
      continue;
    }
    std::optional<ProvenValueSet> Stored;
    for (auto Alternative : std::get<ProvenValueSet>(Value).values()) {
      if (Alternative.ValueKind == RegisterValue::Kind::SymbolicAddress)
        Alternative = Map(Alternative);
      if (!Stored)
        Stored = Alternative;
      else
        Stored->join(Alternative);
    }
    if (Stored && !Stored->unknown())
      Transformed[{Address.ValueKind, Address.Value, Address.Offset, Width}] =
          *Stored;
  }
  Values = std::move(Transformed);
}

size_t MemoryPostconditions::wordCount() const {
  return llvm::count_if(Values, [](const auto &Cell) {
    return std::get<3>(Cell.first) == sizeof(uint64_t);
  });
}

uint64_t MemoryPostconditions::retainedByteEstimate() const {
  uint64_t Allocated = Copies.capacity() * sizeof(InputCopy);
  for (const auto &Copy : Copies)
    Allocated += Copy.Before.Writes.capacity() * sizeof(MemoryWrite);
  for (const auto &[Cell, Value] : Values)
    if (const auto *Origins = std::get_if<ProvenValueSet>(&Value))
      Allocated += Origins->allocatedBytes();
  return Allocated + Values.size() * (sizeof(decltype(Values)::value_type) +
                                      4 * sizeof(void *));
}

} // namespace neverd::sbf::callx_detail

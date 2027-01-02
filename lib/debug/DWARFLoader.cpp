//===- DWARFLoader.cpp - DWARF debug info loader -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// DWARF debug information loading implementation.
///
//===----------------------------------------------------------------------===//

#include "neverd/debug/DWARFLoader.h"

#include "DWARFContexts.h"
#include "DWARFFrames.h"
#include "DWARFReaderPool.h"
#include "FrameVariables.h"
#include "TypeSize.h"

#include "neverd/debug/CompressedSections.h"
#include "neverd/debug/Limits.h"
#include "neverd/debug/ParameterPacks.h"
#include "neverd/ir/DeclaredType.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/Apple/Img4.h"
#include "neverd/loader/Archive/StaticLibrary.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/FrameRegisters.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/SymbolSpelling.h"
#include "neverd/support/FilePath.h"
#include "neverd/types/DWARFArrayBound.h"
#include "neverd/types/DWARFCallingConvention.h"

#define DEBUG_TYPE "neverd-dwarf-loader"
#include "neverd/support/Parallel.h"
#include "neverd/support/StackSizeMain.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/DebugInfo/DWARF/DWARFAbbreviationDeclaration.h"
#include "llvm/DebugInfo/DWARF/DWARFCompileUnit.h"
#include "llvm/DebugInfo/DWARF/DWARFContext.h"
#include "llvm/DebugInfo/DWARF/DWARFDataExtractor.h"
#include "llvm/DebugInfo/DWARF/DWARFDebugAbbrev.h"
#include "llvm/DebugInfo/DWARF/DWARFDebugArangeSet.h"
#include "llvm/DebugInfo/DWARF/DWARFDebugFrame.h"
#include "llvm/DebugInfo/DWARF/DWARFDie.h"
#include "llvm/DebugInfo/DWARF/DWARFFormValue.h"
#include "llvm/DebugInfo/DWARF/DWARFLocationExpression.h"
#include "llvm/DebugInfo/DWARF/DWARFUnit.h"
#include "llvm/DebugInfo/DWARF/LowLevel/DWARFExpression.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/MachOUniversal.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/CheckedArithmetic.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/LEB128.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <array>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <span>

namespace neverd {

namespace dwarf_loader_detail {

namespace {

struct StrictAttributeLookup {
  enum class Status : uint8_t { Absent, Found, Malformed };
  Status TheStatus = Status::Absent;
  llvm::DWARFFormValue Value;
};

/// Whether the value of every attribute of \p Die lies in its unit.  LLVM
/// reads one that does not as if it said something.
bool hasCompleteAttributePayload(
    llvm::DWARFDie Die, const llvm::DWARFAbbreviationDeclaration &Abbrev) {
  const llvm::DWARFUnit *Unit = Die.getDwarfUnit();
  if (!Unit)
    return false;
  const llvm::DWARFDataExtractor Data = Unit->getDebugInfoExtractor();
  const uint64_t End =
      std::min<uint64_t>(Unit->getNextUnitOffset(), Data.size());
  uint64_t Offset = Die.getOffset() + Abbrev.getCodeByteSize();
  if (Offset > End)
    return false;
  // The declaration of most types knows the size of all their attributes.
  if (const std::optional<size_t> All =
          Abbrev.getFixedAttributesByteSize(*Unit))
    return *All <= End - Offset;
  for (const auto &Spec : Abbrev.attributes()) {
    uint64_t Next = Offset;
    if (const std::optional<int64_t> Size = Spec.getByteSize(*Unit)) {
      if (*Size < 0)
        return false;
      Next += static_cast<uint64_t>(*Size);
    } else if (!llvm::DWARFFormValue::skipValue(Spec.Form, Data, &Next,
                                                Unit->getFormParams()) ||
               Next == Offset) {
      return false;
    }
    // The length a block states may even wrap around.
    if (Next < Offset || Next > End)
      return false;
    Offset = Next;
  }
  return true;
}

/// Complete source values may not inherit a guessed field from truncated or
/// duplicate attributes. Display-only conversion keeps its existing policy.
bool completeValueAttributes(llvm::DWARFDie Die) {
  if (!Die.isValid())
    return false;
  const auto *Abbrev = Die.getAbbreviationDeclarationPtr();
  if (!Abbrev || !hasCompleteAttributePayload(Die, *Abbrev))
    return false;
  llvm::SmallDenseSet<unsigned, 16> Seen;
  for (const auto &Spec : Abbrev->attributes())
    if (!Seen.insert(Spec.Attr).second)
      return false;
  return true;
}

StrictAttributeLookup strictAttribute(llvm::DWARFDie Die,
                                      llvm::dwarf::Attribute Wanted) {
  if (!Die.isValid())
    return {StrictAttributeLookup::Status::Malformed, {}};
  const llvm::DWARFAbbreviationDeclaration *Abbrev =
      Die.getAbbreviationDeclarationPtr();
  if (!Abbrev || !hasCompleteAttributePayload(Die, *Abbrev))
    return {StrictAttributeLookup::Status::Malformed, {}};

  unsigned Count = 0;
  for (const llvm::DWARFAbbreviationDeclaration::AttributeSpec &Spec :
       Abbrev->attributes())
    if (Spec.Attr == Wanted)
      ++Count;
  if (Count == 0)
    return {};
  if (Count != 1)
    return {StrictAttributeLookup::Status::Malformed, {}};

  const std::optional<llvm::DWARFFormValue> Value = Die.find(Wanted);
  return Value ? StrictAttributeLookup{StrictAttributeLookup::Status::Found,
                                       *Value}
               : StrictAttributeLookup{StrictAttributeLookup::Status::Malformed,
                                       {}};
}

bool rangesOverlap(std::span<const SubprogramRange> Left,
                   std::span<const SubprogramRange> Right) {
  for (const SubprogramRange &L : Left)
    for (const SubprogramRange &R : Right)
      if (L.first < R.second && R.first < L.second)
        return true;
  return false;
}

bool malformedRanges(std::span<const SubprogramRange> Ranges) {
  return Ranges.empty() || std::any_of(Ranges.begin(), Ranges.end(),
                                       [](const SubprogramRange &Range) {
                                         return Range.first >= Range.second;
                                       });
}

} // namespace

void SubprogramExtentRegistry::insert(va_t Entry,
                                      std::span<const SubprogramRange> Ranges) {
  Record New;
  New.Entry = Entry;
  New.Ranges.assign(Ranges.begin(), Ranges.end());
  New.Ambiguous = Entry == InvalidVA || malformedRanges(Ranges);

  Records.push_back(std::move(New));
  Dirty = true;
}

void SubprogramExtentRegistry::finalize() const {
  if (!Dirty)
    return;
  AmbiguousEntries.clear();
  std::unordered_set<va_t> Entries;
  struct Extent {
    va_t Begin, End;
    size_t Owner;
  };
  std::vector<Extent> Extents;
  std::vector<size_t> Malformed;
  for (size_t I = 0; I < Records.size(); ++I) {
    const Record &R = Records[I];
    if (R.Ambiguous || !Entries.insert(R.Entry).second)
      AmbiguousEntries.insert(R.Entry);
    for (const auto &[Begin, End] : R.Ranges) {
      if (Begin < End)
        Extents.push_back({Begin, End, I});
      else
        Malformed.push_back(I);
    }
  }
  std::sort(Extents.begin(), Extents.end(),
            [](const Extent &A, const Extent &B) {
              return std::tie(A.Begin, A.End, A.Owner) <
                     std::tie(B.Begin, B.End, B.Owner);
            });
  // Connected overlap components need only one sweep. Once a component
  // contains two DIEs, each of its owners overlaps a different owner. Ranges
  // of a single discontiguous DIE do not make that DIE ambiguous by itself.
  for (size_t First = 0; First < Extents.size();) {
    size_t Last = First + 1;
    va_t End = Extents[First].End;
    bool Different = false;
    for (; Last < Extents.size() && Extents[Last].Begin < End; ++Last) {
      End = std::max(End, Extents[Last].End);
      Different |= Extents[Last].Owner != Extents[First].Owner;
    }
    if (Different)
      for (size_t I = First; I < Last; ++I)
        AmbiguousEntries.insert(Records[Extents[I].Owner].Entry);
    First = Last;
  }
  // Retain the old conservative comparison for malformed extents. They are
  // never a trusted owner, but a containing valid DIE must stay ambiguous.
  for (size_t I : Malformed)
    for (const Record &R : Records)
      if (!AmbiguousEntries.contains(R.Entry) &&
          rangesOverlap(R.Ranges, Records[I].Ranges))
        AmbiguousEntries.insert(R.Entry);
  Dirty = false;
}

void SubprogramExtentRegistry::append(SubprogramExtentRegistry &&Other) {
  Records.insert(Records.end(), std::make_move_iterator(Other.Records.begin()),
                 std::make_move_iterator(Other.Records.end()));
  Dirty = true;
}

bool SubprogramExtentRegistry::isAmbiguous(va_t Entry) const {
  finalize();
  return AmbiguousEntries.contains(Entry);
}

ReturnTypeProvenanceStatus
mergeReturnTypeProvenance(ReturnTypeProvenanceStatus Current,
                          ReturnTypeProvenanceStatus Candidate,
                          bool SameConcreteType) {
  using Status = ReturnTypeProvenanceStatus;
  if (Current == Status::Malformed || Candidate == Status::Malformed)
    return Status::Malformed;
  if (Current == Status::Unspecified)
    return Candidate;
  if (Candidate == Status::Unspecified)
    return Current;
  if (Current != Candidate)
    return Status::Malformed;
  if (Current == Status::Value && !SameConcreteType)
    return Status::Malformed;
  return Current;
}

DecodedLocationExpression decodeLocationExpressionShape(
    uint8_t Opcode, std::span<const uint64_t> Operands, bool Complete,
    bool IsFrameBase, std::optional<unsigned> StackPointerRegister,
    std::optional<unsigned> FramePointerRegister) {
  using Base = LocationExpressionBase;
  DecodedLocationExpression Result;
  auto finish = [&](Base Coordinate, int64_t Offset) {
    Result.Base = Complete ? Coordinate : Base::Malformed;
    Result.Offset = Offset;
  };
  auto coordinateForRegister = [&](uint64_t Register) -> std::optional<Base> {
    if (StackPointerRegister && Register == *StackPointerRegister)
      return Base::StackPointer;
    if (FramePointerRegister && Register == *FramePointerRegister)
      return Base::FramePointer;
    return std::nullopt;
  };

  if (Opcode == llvm::dwarf::DW_OP_fbreg && Operands.size() == 1) {
    finish(Base::FrameBase, static_cast<int64_t>(Operands[0]));
  } else if (Opcode == llvm::dwarf::DW_OP_call_frame_cfa && Operands.empty()) {
    finish(Base::CFA, 0);
  } else if (Opcode >= llvm::dwarf::DW_OP_breg0 &&
             Opcode <= llvm::dwarf::DW_OP_breg31 && Operands.size() == 1) {
    const uint64_t Register = Opcode - llvm::dwarf::DW_OP_breg0;
    if (const auto Coordinate = coordinateForRegister(Register))
      finish(*Coordinate, static_cast<int64_t>(Operands[0]));
  } else if (Opcode == llvm::dwarf::DW_OP_bregx && Operands.size() == 2) {
    if (const auto Coordinate = coordinateForRegister(Operands[0]))
      finish(*Coordinate, static_cast<int64_t>(Operands[1]));
  } else if (Opcode >= llvm::dwarf::DW_OP_reg0 &&
             Opcode <= llvm::dwarf::DW_OP_reg31 && Operands.empty()) {
    const uint64_t Register = Opcode - llvm::dwarf::DW_OP_reg0;
    if (IsFrameBase) {
      if (const auto Coordinate = coordinateForRegister(Register))
        finish(*Coordinate, 0);
    } else {
      // A register location holds the value itself and therefore cannot
      // overlap a memory-backed stack object.
      finish(Base::Register, Register);
    }
  } else if (Opcode == llvm::dwarf::DW_OP_regx && Operands.size() == 1) {
    if (IsFrameBase) {
      if (const auto Coordinate = coordinateForRegister(Operands[0]))
        finish(*Coordinate, 0);
    } else {
      finish(Base::Register, Operands[0]);
    }
  } else if (!IsFrameBase && Opcode == llvm::dwarf::DW_OP_addr &&
             Operands.size() == 1) {
    // A complete fixed-address location is outside the stack coordinate
    // space.  Indexed addresses are resolved by DWARFExpression to the same
    // opcode/operand shape before this policy is applied.
    finish(Base::NonStack, 0);
  }
  return Result;
}

} // namespace dwarf_loader_detail

using dwarf_loader_detail::completeValueAttributes;
using dwarf_loader_detail::strictAttribute;
using dwarf_loader_detail::StrictAttributeLookup;

struct DWARFDebugContext::Impl {
  std::unique_ptr<llvm::MemoryBuffer> BinaryBuf;
  std::unique_ptr<llvm::MemoryBuffer> DSYMBuf;
  /// Held by the queries that read DwarfCtx after loading, whose lazy
  /// caches no two readers may fill at once.
  mutable std::mutex ContextMutex;
  /// The object's bytes with its compressed sections expanded, which the
  /// DWARF reader reads in its place (CompressedSections.h).
  std::shared_ptr<const ExpandedObject> Expanded;
  /// Before anything reads line tables, which Expanded holds back until then.
  void needLines() const {
    if (Expanded)
      Expanded->expandLines();
  }
  /// The locations \p Attr of \p Die gives.  Every read of a list of them
  /// comes here or calls needLocations() first: Expanded holds those back too.
  llvm::Expected<llvm::DWARFLocationExpressionsVector>
  locationsOf(llvm::DWARFDie Die, llvm::dwarf::Attribute Attr) const {
    if (const auto Value = Die.find(Attr); Value && Value->getAsSectionOffset())
      needLocations();
    return Die.getLocations(Attr);
  }
  void needLocations() const {
    if (Expanded)
      Expanded->expandLocations();
  }
  /// The object DwarfCtx reads, which it resolves a relocatable object's
  /// relocations through whenever it reads a value: it outlives DwarfCtx.
  std::unique_ptr<llvm::object::ObjectFile> Object;
  std::unique_ptr<llvm::DWARFContext> DwarfCtx;
  /// Where in .debug_info the offsets of the entries being read count from.
  uint64_t InfoBase = 0;

  /// The functions in address order; of several at one address the one read
  /// last is what functionAt() gives.
  std::vector<FunctionSym> FuncList;
  /// The functions as the units list them, until all units are read.
  std::deque<FunctionSym> Unordered;
  const FunctionSym *functionAt(va_t Entry) const;
  std::map<va_t, AuthenticatedReturnValueState> ReturnValueStates;
  /// Entries queried after loading, guarded by ContextMutex.
  mutable std::map<va_t, std::optional<GoMixedResultLayout>> GoMixedResults;
  mutable std::map<va_t, std::optional<GoRegisterResults>> GoRegisterResultsAt;
  llvm::Triple::ArchType MachineArch = llvm::Triple::UnknownArch;
  /// Where the object's symbols say GCC put a copy of a function with
  /// parameters of its own (namesChangedCopy): the section of a relocatable
  /// object, whose sections all start at zero, and the address in it.  Read
  /// before the units, whose readers share it.
  using SectionedAddress = std::pair<uint64_t, va_t>;
  std::shared_ptr<const llvm::DenseSet<SectionedAddress>> ChangedCopies;

  using AddressRange = std::pair<va_t, va_t>;

  using StackCoordinate = dwarf_loader_detail::LocationExpressionBase;
  using FrameLocation = dwarf_loader_detail::FrameLocation;

  struct Location {
    std::optional<AddressRange> Range;
    StackCoordinate Coordinate = StackCoordinate::Malformed;
    int64_t Offset = 0;
    FrameLocation InFrame;
  };

  struct LocalObject {
    VariableSym Variable;
    std::vector<AddressRange> ScopeRanges;
    std::vector<Location> Locations;
    /// A parameter of the function itself, not of one inlined into it.
    bool OwnParameter = false;
    /// Stands for the variables of a scope that could not be read.
    bool Unread = false;
  };

  struct FunctionInfo {
    std::vector<AddressRange> Ranges;
    std::vector<Location> FrameBases;
    FrameRegisters Registers;
    /// The subprogram DIE, parsed again when a decompile asks for its locals.
    /// Keeping every function's locations resident is a second copy of the
    /// debug line and location lists.
    uint64_t LocalDieOffset = 0;
    bool HasLocalDie = false;
  };

  std::map<va_t, FunctionInfo> Functions;
  /// Reads the DIEs of Functions for the queries after loading.
  std::unique_ptr<DWARFReaderPool> Readers;
  /// What was read of the functions queried last, the latest first, by entry:
  /// each worker asks for the function it is at, many times over.
  template <typename Read> class RecentlyRead {
  public:
    /// What \p Fill reads into a new Read, unless the function at \p Entry
    /// was read lately.
    std::shared_ptr<const Read> get(va_t Entry,
                                    llvm::function_ref<void(Read &)> Fill);

  private:
    /// The caller holds Mutex.
    std::shared_ptr<const Read> find(va_t Entry);

    std::mutex Mutex;
    std::deque<std::pair<va_t, std::shared_ptr<const Read>>> Functions;
  };
  using FunctionLocals = std::shared_ptr<const std::vector<LocalObject>>;
  mutable RecentlyRead<std::vector<LocalObject>> RecentLocals;
  mutable RecentlyRead<FrameVariables> RecentFrames;
  /// Each range of each of Functions, by its start, and the greatest end of
  /// the ranges up to each, so that the functions whose ranges contain an
  /// address are found without reading every function (functionsContaining).
  struct FunctionRange {
    va_t Begin;
    va_t End;
    va_t Entry;
  };
  std::vector<FunctionRange> FunctionRanges;
  std::vector<va_t> FunctionRangeEndsSoFar;
  /// Reads FunctionRanges from Functions, which loading has filled.
  void indexFunctionRanges();
  /// The entries of the functions one of whose ranges contains \p PC, in
  /// entry order and each once: those of Functions containsPC finds.
  llvm::SmallVector<va_t, 4> functionsContaining(va_t PC) const;
  dwarf_loader_detail::SubprogramExtentRegistry SubprogramExtents;
  std::vector<DataObjectSym> DataObjects;
  /// Indexes of DataObjects in address order. Equal addresses keep the
  /// order they were parsed, which resolveDataObject walks.
  std::vector<size_t> DataObjectByAddress;
  void indexDataObjects();

  std::optional<unsigned> DwarfStackPointerReg;
  std::optional<unsigned> DwarfFramePointerReg;

  bool Loaded = false;
  bool AuthenticatedObjectExtents = false;

  /// The type a DIE declares, found on the DIE or on the declarations its
  /// DW_AT_specification and DW_AT_abstract_origin chain names.
  struct DeclaredTypeResolution {
    enum class Status : uint8_t { Absent, Found, Malformed };
    Status TheStatus = Status::Absent;
    llvm::DWARFDie TypeDie;
  };

  TypeRef convertDwarfType(llvm::DWARFDie Die, int Depth = 0,
                           bool CompleteValue = false) const;
  using RecordSignatureTypes =
      llvm::DenseMap<std::pair<const llvm::DWARFUnit *, uint64_t>, TypeRef>;
  TypeRef signatureType(llvm::DWARFDie Die,
                        RecordSignatureTypes &Records) const;
  std::optional<AuthenticatedRecordParameter>
  recordParameter(llvm::DWARFDie Die, va_t Entry) const;
  /// recordParameter() of each parameter of the function \p Die that it is
  /// for, read when a query asks: only a location list says where one enters.
  std::vector<AuthenticatedRecordParameter> recordParameters(llvm::DWARFDie Die,
                                                             va_t Entry) const;
  /// Where each formal parameter of the i386 function \p Die enters it at
  /// \p Entry, where one enters in a register: GCC passes a local function's
  /// first three there (regparm) and clang its first two (fastcc), where
  /// cdecl, the platform's convention, passes none.  Empty where none does.
  std::vector<SourceABIValueLocation>
  parameterEntryLocations(llvm::DWARFDie Die, va_t Entry) const;
  /// Where the formal parameter \p Param enters its function at \p Entry: the
  /// general register a location covering the entry names, or the one whose
  /// entry value another location takes; the caller's slots, where the
  /// covering location is memory the frame base or ESP addresses; else none.
  SourceABIValueLocation parameterEntryLocation(llvm::DWARFDie Param,
                                                va_t Entry) const;
  static DeclaredTypeResolution resolveDeclaredType(llvm::DWARFDie Die);
  /// Whether the code of the subprogram \p Die, entered at \p Entry of the
  /// section \p Section, takes other parameters than those the DIE lists, one
  /// to a position: the optimizer dropped some, folded a constant into the
  /// body or passes what a pointer addressed in its place.  Its symbol says so
  /// (GCC), its calling convention (LLVM), or a list that is not the declared
  /// function's.
  bool changedParameters(llvm::DWARFDie Die, uint64_t Section,
                         va_t Entry) const;
  enum class ParameterForm { OneWord, I386Regparm };
  static bool visitIntegerParameters(
      llvm::DWARFDie Die, unsigned Word, ParameterForm Form,
      llvm::function_ref<bool(llvm::DWARFDie, uint16_t, bool)> Visit);
  static bool visitI386CloneParameters(
      va_t Entry, llvm::DWARFDie Die,
      llvm::function_ref<bool(llvm::DWARFDie, uint16_t, bool)> Visit);
  llvm::DWARFDie declaredTypeDie(llvm::DWARFDie Die) const;
  static AuthenticatedReturnValueState classifyReturnValue(llvm::DWARFDie Die,
                                                           int Depth = 0);
  /// What the DWARF of the Go function \p Die, entered at \p Entry, says it
  /// returns, where Go's DWARF differs from C's: the type, null where the
  /// DWARF does not say, and how it comes back.  None for a function of
  /// another language, or of a Go unit built with the stack ABI, whose
  /// results are no value C returns.
  std::optional<std::pair<TypeRef, AuthenticatedReturnValueState>>
  goReturnValue(llvm::DWARFDie Die, va_t Entry,
                RecordSignatureTypes &Records) const;
  std::optional<GoMixedResultLayout>
  goMixedResultLayout(llvm::DWARFDie Die) const;
  std::optional<GoRegisterResults> goRegisterResults(llvm::DWARFDie Die) const;
  std::vector<Location> decodeLocations(llvm::DWARFDie Die,
                                        llvm::dwarf::Attribute Attr,
                                        llvm::DWARFUnit *Unit,
                                        bool IsFrameBase) const;
  VariableExtentLookup lookupLocal(va_t FuncAddr, va_t UsePC, int64_t Offset,
                                   StackCoordinate Coordinate) const;
  /// The locals of the subprogram \p Function, entered at \p Entry.
  FunctionLocals localsFor(va_t Entry, const FunctionInfo &Function) const;
  /// Those of them it keeps in its frame, by their places.
  std::shared_ptr<const FrameVariables>
  frameOf(va_t Entry, const FunctionInfo &Function) const {
    return RecentFrames.get(Entry, [&](FrameVariables &Frame) {
      readFrame(Entry, Function, Frame);
    });
  }
  void readFrame(va_t Entry, const FunctionInfo &Function,
                 FrameVariables &Frame) const;
  void parseCompileUnits(const llvm::object::ObjectFile &Object);
  /// Reads the units of .debug_info that \p Reader has from the \p Begin-th
  /// on, up to the \p End-th or until they take \p Bytes, and returns the
  /// first it leaves; \p Apart, that may also be one whose entries can name
  /// another unit's.
  size_t parseUnits(llvm::DWARFContext &Reader, size_t Begin, size_t End,
                    uint64_t Bytes, bool Apart = false);
  /// Reads the units [\p Begin, \p End) of \p Whole a few at a time, each
  /// through a reader that has only those, and returns the first it leaves:
  /// \p End, or one whose entries can name another unit's.  \p Offsets holds
  /// where every unit starts, and where the last one ends.
  size_t parseUnitsApart(const llvm::DWARFObject &Whole,
                         llvm::ArrayRef<uint64_t> Offsets, size_t Begin,
                         size_t End);
  /// Reads the units [\p Begin, \p End) of \p Object, which DwarfCtx reads,
  /// and goes on with a fresh reader every so often.
  void parseUnitsInBatches(const llvm::object::ObjectFile &Object, size_t Begin,
                           size_t End);
  void parseFunction(llvm::DWARFDie Die, llvm::DWARFUnit *Unit,
                     bool UnitDescribesSignatures,
                     RecordSignatureTypes &Records);
  void parseFunctionLocals(llvm::DWARFDie Die,
                           llvm::ArrayRef<AddressRange> ScopeRanges,
                           std::vector<LocalObject> &Objects) const;
  void parseLocalVariable(llvm::DWARFDie Die, bool IsParam, bool OwnParameter,
                          llvm::ArrayRef<AddressRange> ScopeRanges,
                          std::vector<LocalObject> &Objects) const;
  void parseGlobalVariable(llvm::DWARFDie Die, llvm::DWARFUnit *Unit);
};

DWARFDebugContext::~DWARFDebugContext() = default;

std::filesystem::path dSYMBundleFile(const std::filesystem::path &Bundle) {
  // A directory that cannot be read holds no bundle: the queries that ask
  // before a load must not throw.
  std::error_code EC;
  const auto DwarfDir = Bundle / "Contents" / "Resources" / "DWARF";
  if (!std::filesystem::exists(DwarfDir, EC))
    return {};
  for (std::filesystem::directory_iterator It(DwarfDir, EC), End;
       !EC && It != End; It.increment(EC))
    if (std::error_code FileEC; It->is_regular_file(FileEC))
      return It->path();
  return {};
}

std::filesystem::path findDSYMFile(const std::filesystem::path &BinaryPath) {
  std::error_code EC;
  auto Bundle = BinaryPath;
  Bundle += ".dSYM";
  if (auto File = dSYMBundleFile(Bundle); !File.empty())
    return File;

  auto Parent = BinaryPath.parent_path();
  if (Parent.empty())
    Parent = ".";
  const auto Stem = BinaryPath.stem();
  for (std::filesystem::directory_iterator It(Parent, EC), End;
       !EC && It != End; It.increment(EC)) {
    std::error_code EntryEC;
    if (It->path().extension() != ".dSYM" || !It->is_directory(EntryEC) ||
        It->path().stem() != Stem)
      continue;
    if (auto File = dSYMBundleFile(It->path()); !File.empty())
      return File;
  }
  return {};
}

static std::unique_ptr<llvm::object::ObjectFile> getObjectFromBuffer(
    llvm::MemoryBuffer &Buf,
    std::optional<llvm::Triple::ArchType> RequiredArch = std::nullopt,
    std::span<const uint8_t> PreferredBytes = {}) {
  auto hasBytes = [](const llvm::object::ObjectFile &Obj,
                     std::span<const uint8_t> Bytes) {
    const llvm::StringRef Data = Obj.getData();
    return Data.size() == Bytes.size() &&
           std::equal(Bytes.begin(), Bytes.end(),
                      reinterpret_cast<const uint8_t *>(Data.data()));
  };

  auto BinOr =
      llvm::object::ObjectFile::createObjectFile(Buf.getMemBufferRef());
  if (BinOr) {
    if (!RequiredArch || (*BinOr)->getArch() == *RequiredArch)
      return std::move(*BinOr);
    return nullptr;
  }
  llvm::consumeError(BinOr.takeError());

  auto UniOr =
      llvm::object::MachOUniversalBinary::create(Buf.getMemBufferRef());
  if (!UniOr) {
    llvm::consumeError(UniOr.takeError());
    return nullptr;
  }
  auto &Uni = *UniOr;
  std::unique_ptr<llvm::object::ObjectFile> Fallback;
  for (auto &ObjForArch : Uni->objects()) {
    auto ObjOr = ObjForArch.getAsObjectFile();
    if (ObjOr) {
      if (RequiredArch && (*ObjOr)->getArch() != *RequiredArch)
        continue;
      if (!PreferredBytes.empty() && hasBytes(**ObjOr, PreferredBytes))
        return std::move(*ObjOr);
      if (!Fallback)
        Fallback = std::move(*ObjOr);
      continue;
    }
    llvm::consumeError(ObjOr.takeError());
  }
  return Fallback;
}

/// A copy of the member of the static library \p Buf whose bytes are
/// \p Bytes, the object a load read; none when no member holds them.
static std::unique_ptr<llvm::MemoryBuffer>
archiveMemberHolding(const llvm::MemoryBuffer &Buf,
                     std::span<const uint8_t> Bytes) {
  if (Bytes.empty())
    return nullptr;
  auto Library = llvm::object::Archive::create(Buf.getMemBufferRef());
  if (!Library) {
    llvm::consumeError(Library.takeError());
    return nullptr;
  }
  auto Members = archive::listMembers(**Library);
  if (!Members) {
    llvm::consumeError(Members.takeError());
    return nullptr;
  }
  const llvm::StringRef Wanted(reinterpret_cast<const char *>(Bytes.data()),
                               Bytes.size());
  for (const archive::Member &M : *Members)
    if (!M.External && M.Bytes == Wanted)
      return llvm::MemoryBuffer::getMemBufferCopy(
          M.Bytes, Buf.getBufferIdentifier().str() + "(" + M.Name + ")");
  return nullptr;
}

/// \p Obj, or the copy of it whose compressed sections \p Expanded keeps
/// expanded, for a DWARF reader without decompressors.
static std::unique_ptr<llvm::object::ObjectFile>
withExpandedSections(std::unique_ptr<llvm::object::ObjectFile> Obj,
                     std::shared_ptr<const ExpandedObject> &Expanded) {
  Expanded = expandCompressedSections(Obj->getData());
  if (!Expanded)
    return Obj;
  auto Plain = llvm::object::ObjectFile::createObjectFile(
      llvm::MemoryBufferRef(Expanded->bytes(), Obj->getFileName()));
  if (!Plain) {
    llvm::consumeError(Plain.takeError());
    Expanded.reset();
    return Obj;
  }
  return std::move(*Plain);
}

/// The section of DWARF units as an object format's reader names it, without
/// the format's own prefix.
static constexpr llvm::StringLiteral UnitSectionName("debug_info");

bool hasDWARFUnitSection(const llvm::object::ObjectFile &Obj) {
  for (const llvm::object::SectionRef &Section : Obj.sections()) {
    llvm::Expected<llvm::StringRef> Name = Section.getName();
    if (!Name) {
      // The reader says what is wrong with it.
      llvm::consumeError(Name.takeError());
      return true;
    }
    if (Name->ends_with(UnitSectionName) ||
        Obj.mapDebugSectionName(Name->ltrim("._")) == UnitSectionName)
      return true;
  }
  return false;
}

static bool hasUnits(std::unique_ptr<llvm::object::ObjectFile> Object) {
  if (!Object || !hasDWARFUnitSection(*Object))
    return false;
  std::shared_ptr<const ExpandedObject> Expanded;
  Object = withExpandedSections(std::move(Object), Expanded);
  const auto Context = llvm::DWARFContext::create(*Object);
  return Context && Context->getNumCompileUnits() > 0;
}

bool hasELFDWARFUnits(std::span<const uint8_t> Bytes) {
  auto Object = llvm::object::ObjectFile::createObjectFile(
      {llvm::toStringRef(llvm::ArrayRef(Bytes.data(), Bytes.size())), "ELF"});
  if (!Object) {
    llvm::consumeError(Object.takeError());
    return false;
  }
  return (*Object)->isELF() && hasUnits(std::move(*Object));
}

bool hasDWARFUnits(const std::filesystem::path &Path) {
  auto Buffer = llvm::MemoryBuffer::getFile(pathToUTF8(Path), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer)
    return false;
  return hasUnits(getObjectFromBuffer(**Buffer));
}

static bool objectBytesEqual(llvm::StringRef Data,
                             std::span<const uint8_t> Bytes) {
  if (Bytes.empty())
    return false;
  return Data.size() == Bytes.size() &&
         std::equal(Bytes.begin(), Bytes.end(),
                    reinterpret_cast<const uint8_t *>(Data.data()));
}

static std::optional<std::array<uint8_t, 16>>
machOUUID(const llvm::object::ObjectFile &Obj) {
  const auto *MachO = llvm::dyn_cast<llvm::object::MachOObjectFile>(&Obj);
  if (!MachO)
    return std::nullopt;
  llvm::ArrayRef<uint8_t> Bytes = MachO->getUuid();
  if (Bytes.size() != 16)
    return std::nullopt;
  std::array<uint8_t, 16> UUID{};
  std::copy(Bytes.begin(), Bytes.end(), UUID.begin());
  return UUID;
}

static std::optional<unsigned>
dwarfStackPointerRegister(llvm::Triple::ArchType Arch) {
  switch (Arch) {
  case llvm::Triple::x86:
    return 4;
  case llvm::Triple::x86_64:
    return 7;
  case llvm::Triple::arm:
  case llvm::Triple::armeb:
  case llvm::Triple::thumb:
  case llvm::Triple::thumbeb:
    return 13;
  case llvm::Triple::aarch64:
  case llvm::Triple::aarch64_be:
    return 31;
  case llvm::Triple::mips:
  case llvm::Triple::mipsel:
  case llvm::Triple::mips64:
  case llvm::Triple::mips64el:
    return 29;
  default:
    return std::nullopt;
  }
}

static std::optional<unsigned>
dwarfFramePointerRegister(llvm::Triple::ArchType Arch) {
  switch (Arch) {
  case llvm::Triple::x86:
    return 5;
  case llvm::Triple::x86_64:
    return 6;
  case llvm::Triple::arm:
  case llvm::Triple::armeb:
  case llvm::Triple::thumb:
  case llvm::Triple::thumbeb:
    return 11;
  case llvm::Triple::aarch64:
  case llvm::Triple::aarch64_be:
    return 29;
  case llvm::Triple::mips:
  case llvm::Triple::mipsel:
  case llvm::Triple::mips64:
  case llvm::Triple::mips64el:
    return 30;
  default:
    return std::nullopt;
  }
}

/// Where \p Object's symbols name a copy of a function with parameters of its
/// own (DWARFDebugContext::Impl::ChangedCopies).
static std::shared_ptr<const llvm::DenseSet<std::pair<uint64_t, va_t>>>
changedCopies(const llvm::object::ObjectFile &Object) {
  auto Copies = std::make_shared<llvm::DenseSet<std::pair<uint64_t, va_t>>>();
  const bool Relocatable = Object.isRelocatableObject();
  const std::vector<va_t> Loaded = loadedSectionAddresses(Object);
  for (const llvm::object::SymbolRef &Symbol : Object.symbols()) {
    auto Name = Symbol.getName();
    if (!Name) {
      llvm::consumeError(Name.takeError());
      continue;
    }
    if (!namesChangedCopy(*Name))
      continue;
    auto Address = Symbol.getAddress();
    auto Section = Symbol.getSection();
    if (Address && Section && *Section != Object.section_end()) {
      const uint64_t Index = (*Section)->getIndex();
      const va_t Moved =
          Index < Loaded.size() ? Loaded[Index] - (*Section)->getAddress() : 0;
      Copies->insert(
          {Relocatable ? Index : llvm::object::SectionedAddress::UndefSection,
           *Address + Moved});
    }
    if (!Address)
      llvm::consumeError(Address.takeError());
    if (!Section)
      llvm::consumeError(Section.takeError());
  }
  return Copies;
}

std::unique_ptr<DWARFDebugContext>
DWARFDebugContext::load(const std::filesystem::path &BinaryPath,
                        BinaryFormat Format, DWARFLoadTrust Trust,
                        std::span<const uint8_t> ExpectedImageBytes,
                        std::optional<llvm::Triple::ArchType> RequiredArch) {
  return loadImpl(BinaryPath, Format, Trust, ExpectedImageBytes, RequiredArch,
                  nullptr);
}

std::unique_ptr<DWARFDebugContext>
DWARFDebugContext::loadImage(const std::filesystem::path &BinaryPath,
                             const BinaryImage &Image) {
  const bool Wrapped =
      Image.Format == BinaryFormat::ELF && Image.LinuxContainer;
  return loadImpl(BinaryPath, Image.Format, DWARFLoadTrust::InImage, Image.Raw,
                  std::nullopt, Wrapped ? &Image : nullptr);
}

std::unique_ptr<DWARFDebugContext>
DWARFDebugContext::loadImpl(const std::filesystem::path &BinaryPath,
                            BinaryFormat Format, DWARFLoadTrust Trust,
                            std::span<const uint8_t> ExpectedImageBytes,
                            std::optional<llvm::Triple::ArchType> RequiredArch,
                            const BinaryImage *LinuxImage) {
  auto Ctx = std::unique_ptr<DWARFDebugContext>(new DWARFDebugContext());
  Ctx->PImpl = std::make_unique<Impl>();

  auto BufOr = llvm::MemoryBuffer::getFile(pathToUTF8(BinaryPath));
  if (!BufOr) {
    llvm::WithColor::warning()
        << "debug: cannot open " << pathToUTF8(BinaryPath) << "\n";
    return Ctx;
  }
  Ctx->PImpl->BinaryBuf = std::move(*BufOr);
  if (LinuxImage) {
    // The file is the storage wrapper. Only reuse the original decoded
    // payload while both snapshots still match the loader's identities.
    const auto &File = *Ctx->PImpl->BinaryBuf;
    const auto &Container = *LinuxImage->LinuxContainer;
    if (!LinuxImage->InputFileSHA256 ||
        Container.KernelSize != LinuxImage->Raw.size() ||
        llvm::SHA256::hash(llvm::arrayRefFromStringRef(File.getBuffer())) !=
            *LinuxImage->InputFileSHA256 ||
        llvm::SHA256::hash(LinuxImage->Raw) != Container.KernelSHA256)
      return Ctx;
    // A debug context can outlive the session's image.
    Ctx->PImpl->BinaryBuf = llvm::MemoryBuffer::getMemBufferCopy(
        llvm::toStringRef(LinuxImage->Raw), File.getBufferIdentifier());
  }
  // A member of a static library: the object whose bytes the image holds,
  // read from a copy, as an archive aligns its members to two bytes only.
  if (archive::hasArchiveMagic(Ctx->PImpl->BinaryBuf->getBuffer())) {
    std::unique_ptr<llvm::MemoryBuffer> Member =
        archiveMemberHolding(*Ctx->PImpl->BinaryBuf, ExpectedImageBytes);
    if (!Member)
      return Ctx;
    Ctx->PImpl->BinaryBuf = std::move(Member);
  }
  // An Image4 container: the payload the image was read from, decoded.
  if (img4::isImg4(
          llvm::arrayRefFromStringRef(Ctx->PImpl->BinaryBuf->getBuffer()))) {
    llvm::Expected<img4::Container> Container = img4::read(
        llvm::arrayRefFromStringRef(Ctx->PImpl->BinaryBuf->getBuffer()));
    if (!Container || !Container->Image) {
      if (!Container)
        llvm::consumeError(Container.takeError());
      return Ctx;
    }
    llvm::Expected<std::vector<uint8_t>> Payload =
        img4::decode(*Container->Image, limits::loader::kMaxImg4PayloadBytes);
    if (!Payload) {
      llvm::consumeError(Payload.takeError());
      return Ctx;
    }
    Ctx->PImpl->BinaryBuf = llvm::MemoryBuffer::getMemBufferCopy(
        llvm::toStringRef(*Payload),
        Ctx->PImpl->BinaryBuf->getBufferIdentifier());
  }

  auto Obj = getObjectFromBuffer(*Ctx->PImpl->BinaryBuf, RequiredArch,
                                 ExpectedImageBytes);
  if (!Obj) {
    llvm::WithColor::warning()
        << "debug: cannot parse object file " << pathToUTF8(BinaryPath) << "\n";
    return Ctx;
  }

  const llvm::Triple::ArchType MainArch = Obj->getArch();
  const std::optional<std::array<uint8_t, 16>> MainUUID = machOUUID(*Obj);
  // Asked only of an object that has debug information: the answer takes all
  // of its bytes.
  const auto SnapshotMatches = [Data = Obj->getData(), ExpectedImageBytes] {
    return objectBytesEqual(Data, ExpectedImageBytes);
  };
  Ctx->PImpl->DwarfStackPointerReg = dwarfStackPointerRegister(MainArch);
  Ctx->PImpl->MachineArch = MainArch;
  Ctx->PImpl->DwarfFramePointerReg = dwarfFramePointerRegister(MainArch);

  bool HasDwarf = hasDWARFUnitSection(*Obj);
  if (HasDwarf) {
    Obj = withExpandedSections(std::move(Obj), Ctx->PImpl->Expanded);
    Ctx->PImpl->DwarfCtx = openDWARF(*Obj);
    if (!Ctx->PImpl->DwarfCtx) {
      llvm::WithColor::warning() << "debug: cannot create DWARFContext for "
                                 << pathToUTF8(BinaryPath) << "\n";
      return Ctx;
    }
    HasDwarf = Ctx->PImpl->DwarfCtx->getNumCompileUnits() > 0;
  }
  Ctx->PImpl->AuthenticatedObjectExtents =
      HasDwarf && Trust == DWARFLoadTrust::InImage && SnapshotMatches();

  if (!HasDwarf && Format == BinaryFormat::MachO) {
    auto DSYMPath = findDSYMFile(BinaryPath);
    if (!DSYMPath.empty()) {
      LLVM_DEBUG(llvm::dbgs() << "debug: loading dSYM from "
                              << pathToUTF8(DSYMPath) << "\n");
      auto DSYMBufOr = llvm::MemoryBuffer::getFile(pathToUTF8(DSYMPath));
      if (DSYMBufOr) {
        Ctx->PImpl->DSYMBuf = std::move(*DSYMBufOr);
        auto DSYMObj = getObjectFromBuffer(*Ctx->PImpl->DSYMBuf, MainArch);
        if (DSYMObj) {
          Ctx->PImpl->DwarfStackPointerReg =
              dwarfStackPointerRegister(DSYMObj->getArch());
          Ctx->PImpl->DwarfFramePointerReg =
              dwarfFramePointerRegister(DSYMObj->getArch());
          Ctx->PImpl->DwarfCtx = openDWARF(*DSYMObj);
          HasDwarf = Ctx->PImpl->DwarfCtx &&
                     Ctx->PImpl->DwarfCtx->getNumCompileUnits() > 0;
          const std::optional<std::array<uint8_t, 16>> DSYMUUID =
              machOUUID(*DSYMObj);
          Ctx->PImpl->AuthenticatedObjectExtents =
              HasDwarf && Trust == DWARFLoadTrust::InImage && MainUUID &&
              DSYMUUID && *MainUUID == *DSYMUUID && SnapshotMatches();
          Obj = std::move(DSYMObj);
        }
      }
    }
  }

  if (!HasDwarf) {
    LLVM_DEBUG(llvm::dbgs() << "debug: no DWARF info found for "
                            << pathToUTF8(BinaryPath) << "\n");
    return Ctx;
  }

  LLVM_DEBUG(llvm::dbgs() << "debug: "
                          << Ctx->PImpl->DwarfCtx->getNumCompileUnits()
                          << " compile units found" << "\n");
  uint64_t LargestUnit = 0;
  for (const auto &Unit : Ctx->PImpl->DwarfCtx->info_section_units())
    LargestUnit = std::max(LargestUnit, Unit->getLength());
  Ctx->PImpl->ChangedCopies = changedCopies(*Obj);
  Ctx->PImpl->parseCompileUnits(*Obj);
  Ctx->PImpl->Object = std::move(Obj);
  Ctx->PImpl->Readers = std::make_unique<DWARFReaderPool>(
      Ctx->PImpl->Object->getMemoryBufferRef(), LargestUnit);
  Ctx->PImpl->Loaded = true;

  LLVM_DEBUG(llvm::dbgs() << "debug: loaded " << Ctx->PImpl->FuncList.size()
                          << " functions with debug info" << "\n");
  return Ctx;
}

/// The parameters the function \p Die lists and the DIE of its `...`, in
/// order.  GCC lists the parameters a C++ parameter pack expands to under a DIE
/// of the pack.
static llvm::SmallVector<llvm::DWARFDie, 8>
listedParameters(llvm::DWARFDie Die) {
  using namespace llvm::dwarf;
  llvm::SmallVector<llvm::DWARFDie, 8> Listed;
  for (const llvm::DWARFDie Child : Die.children())
    if (Child.getTag() == DW_TAG_formal_parameter ||
        Child.getTag() == DW_TAG_unspecified_parameters)
      Listed.push_back(Child);
    else if (Child.getTag() == DW_TAG_GNU_formal_parameter_pack)
      for (const llvm::DWARFDie Part : Child.children())
        if (Part.getTag() == DW_TAG_formal_parameter)
          Listed.push_back(Part);
  return Listed;
}

std::vector<SourceABIValueLocation>
DWARFDebugContext::Impl::parameterEntryLocations(llvm::DWARFDie Die,
                                                 va_t Entry) const {
  std::vector<SourceABIValueLocation> Entries;
  if (MachineArch != llvm::Triple::x86)
    return Entries;
  bool InRegister = false;
  for (const llvm::DWARFDie Child : listedParameters(Die)) {
    if (Child.getTag() != llvm::dwarf::DW_TAG_formal_parameter)
      continue;
    Entries.push_back(parameterEntryLocation(Child, Entry));
    InRegister |= Entries.back().Kind == SourceABICarrierKind::IntegerRegister;
  }
  if (!InRegister)
    Entries.clear();
  return Entries;
}

SourceABIValueLocation
DWARFDebugContext::Impl::parameterEntryLocation(llvm::DWARFDie Param,
                                                va_t Entry) const {
  auto Locations = locationsOf(Param, llvm::dwarf::DW_AT_location);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    return {};
  }
  // i386's DWARF numbers the general registers as its encoding does: EAX,
  // ECX, EDX, EBX, ESP, EBP, ESI, EDI.  No parameter enters in ESP.
  auto GeneralRegister = [](uint8_t Code) -> std::optional<uint64_t> {
    if (Code < llvm::dwarf::DW_OP_reg0 || Code > llvm::dwarf::DW_OP_reg7 ||
        Code == llvm::dwarf::DW_OP_reg4)
      return std::nullopt;
    return x86reg::generalReg(Code - llvm::dwarf::DW_OP_reg0);
  };
  std::optional<SourceABIValueLocation> Found;
  bool Conflict = false;
  auto Note = [&](SourceABICarrierKind Kind, uint64_t Register) {
    if (Found && (Found->Kind != Kind || Found->RegisterOffset != Register))
      Conflict = true;
    Found.emplace();
    Found->Kind = Kind;
    Found->RegisterOffset = Register;
  };
  auto *Unit = Param.getDwarfUnit();
  for (const auto &Location : *Locations) {
    llvm::StringRef Raw(reinterpret_cast<const char *>(Location.Expr.data()),
                        Location.Expr.size());
    llvm::DataExtractor Data(Raw, Unit->isLittleEndian(),
                             Unit->getAddressByteSize());
    llvm::DWARFExpression Expression(Data, Unit->getAddressByteSize(),
                                     Unit->getFormat());
    llvm::SmallVector<std::pair<uint8_t, uint64_t>, 4> Ops;
    bool Valid = true;
    for (const auto &Op : Expression) {
      if (Op.isError() || Ops.size() == 4) {
        Valid = false;
        break;
      }
      Ops.push_back({Op.getCode(),
                     Op.getNumOperands() ? Op.getRawOperand(0) : uint64_t()});
    }
    if (!Valid || Ops.empty())
      continue;
    // The value the register held at the entry, wherever the location
    // applies: DWARF 5's DW_OP_entry_value, GCC's DW_OP_GNU_entry_value.
    if (Ops.size() == 3 &&
        (Ops[0].first == llvm::dwarf::DW_OP_entry_value ||
         Ops[0].first == llvm::dwarf::DW_OP_GNU_entry_value) &&
        Ops[0].second == 1 && Ops[2].first == llvm::dwarf::DW_OP_stack_value) {
      if (const auto Register = GeneralRegister(Ops[1].first))
        Note(SourceABICarrierKind::IntegerRegister, *Register);
      continue;
    }
    if (Location.Range &&
        !(Location.Range->valid() && Location.Range->LowPC <= Entry &&
          Entry < Location.Range->HighPC))
      continue;
    if (Ops.size() != 1)
      continue;
    if (const auto Register = GeneralRegister(Ops[0].first))
      Note(SourceABICarrierKind::IntegerRegister, *Register);
    else if (Ops[0].first == llvm::dwarf::DW_OP_fbreg ||
             Ops[0].first == llvm::dwarf::DW_OP_breg4)
      Note(SourceABICarrierKind::Stack, 0);
  }
  if (!Found || Conflict)
    return {};
  return *Found;
}

std::optional<AuthenticatedRecordParameter>
DWARFDebugContext::Impl::recordParameter(llvm::DWARFDie Die, va_t Entry) const {
  llvm::DWARFDie Type = declaredTypeDie(Die);
  bool Pointer = false;
  unsigned Depth = 0;
  for (; Type &&
         Depth < ::neverd::limits::debug::
                     kDWARFLoaderDWARFDebugContextImplRecordParameterDepthLimit;
       ++Depth) {
    const auto Tag = Type.getTag();
    if (Tag == llvm::dwarf::DW_TAG_pointer_type) {
      if (Pointer || !Type.getDwarfUnit() ||
          Type.getDwarfUnit()->getAddressByteSize() != 8)
        return std::nullopt;
      auto Width = strictAttribute(Type, llvm::dwarf::DW_AT_byte_size);
      if (Width.TheStatus == StrictAttributeLookup::Status::Malformed ||
          (Width.TheStatus == StrictAttributeLookup::Status::Found &&
           Width.Value.getAsUnsignedConstant() != 8))
        return std::nullopt;
      Pointer = true;
    } else if (Tag != llvm::dwarf::DW_TAG_typedef &&
               Tag != llvm::dwarf::DW_TAG_const_type &&
               Tag != llvm::dwarf::DW_TAG_volatile_type &&
               Tag != llvm::dwarf::DW_TAG_restrict_type) {
      break;
    }
    auto Next = strictAttribute(Type, llvm::dwarf::DW_AT_type);
    if (Next.TheStatus != StrictAttributeLookup::Status::Found)
      return std::nullopt;
    Type = Type.getAttributeValueAsReferencedDie(Next.Value);
  }
  if (!Pointer || !Type ||
      Depth == ::neverd::limits::debug::kMaxDWARFUnwrapDepth ||
      (Type.getTag() != llvm::dwarf::DW_TAG_structure_type &&
       Type.getTag() != llvm::dwarf::DW_TAG_class_type))
    return std::nullopt;
  const auto Width = strictAttribute(Type, llvm::dwarf::DW_AT_byte_size);
  if (Width.TheStatus != StrictAttributeLookup::Status::Found)
    return std::nullopt;
  auto Bytes = Width.Value.getAsUnsignedConstant();
  if (!Bytes || *Bytes == 0 || *Bytes > (1u << 20) || !Type.getShortName())
    return std::nullopt;
  std::string Qualified;
  llvm::raw_string_ostream NameOS(Qualified);
  llvm::dumpTypeQualifiedName(Type, NameOS);
  if (Qualified.empty() ||
      Qualified.size() >
          ::neverd::limits::debug::
              kDWARFLoaderDWARFDebugContextImplRecordParameterQualifiedSizeLimit)
    return std::nullopt;

  auto Locations = locationsOf(Die, llvm::dwarf::DW_AT_location);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    return std::nullopt;
  }
  std::optional<unsigned> Register;
  for (const auto &Location : *Locations) {
    if (Location.Range &&
        !(Location.Range->valid() && Location.Range->LowPC <= Entry &&
          Entry < Location.Range->HighPC))
      continue;
    llvm::StringRef Raw(reinterpret_cast<const char *>(Location.Expr.data()),
                        Location.Expr.size());
    auto *Unit = Die.getDwarfUnit();
    llvm::DataExtractor Data(Raw, Unit->isLittleEndian(),
                             Unit->getAddressByteSize());
    llvm::DWARFExpression Expression(Data, Unit->getAddressByteSize(),
                                     Unit->getFormat());
    auto It = Expression.begin();
    if (It == Expression.end() || It->isError())
      return std::nullopt;
    const auto Code = It->getCode();
    std::optional<unsigned> Current;
    if (Code >= llvm::dwarf::DW_OP_reg0 && Code <= llvm::dwarf::DW_OP_reg31)
      Current = Code - llvm::dwarf::DW_OP_reg0;
    else if (Code == llvm::dwarf::DW_OP_regx &&
             It->getRawOperands().size() == 1 && It->getRawOperands()[0] <= 31)
      Current = static_cast<unsigned>(It->getRawOperands()[0]);
    ++It;
    if (!Current || It != Expression.end() || (Register && Register != Current))
      return std::nullopt;
    Register = Current;
  }
  if (!Register)
    return std::nullopt;
  uint64_t Physical = 0;
  if (MachineArch == llvm::Triple::aarch64 && *Register < 8) {
    Physical = getTargetRegInfo(Arch::AArch64).IntParamRegs[*Register];
  } else if (MachineArch == llvm::Triple::x86_64) {
    constexpr unsigned DwarfArgs[] = {5, 4, 1, 2, 8, 9};
    auto At = std::find(std::begin(DwarfArgs), std::end(DwarfArgs), *Register);
    if (At == std::end(DwarfArgs))
      return std::nullopt;
    Physical =
        getTargetRegInfo(Arch::X64).IntParamRegs[At - std::begin(DwarfArgs)];
  } else {
    return std::nullopt;
  }
  return AuthenticatedRecordParameter{Physical, std::move(Qualified),
                                      static_cast<uint32_t>(*Bytes)};
}

namespace {

/// The size and alignment of a value the debug information describes; the
/// alignment is 0 where the layout does not say it.
struct ValueShape {
  uint64_t Bytes = 0;
  uint64_t Align = 0;
};

/// The scalars of a value, as the debug information lays it out.
struct ValueLayout {
  std::vector<NdScalarLeaf> Leaves;
  /// False once a part's scalars are not described, or there are more than
  /// kMaxLayoutLeaves; the value's alignment may still be known.
  bool LeavesKnown = true;

  void add(uint64_t Offset, uint64_t Size, bool Floating) {
    if (!LeavesKnown ||
        Leaves.size() >= ::neverd::limits::debug::kDWARFLoaderMaxLayoutLeaves ||
        !Size || Offset + Size > UINT16_MAX) {
      LeavesKnown = false;
      return;
    }
    Leaves.push_back(
        {static_cast<uint16_t>(Offset), static_cast<uint16_t>(Size), Floating});
  }
};

// A scalar size does not imply an alignment above the native scalar ABI.
constexpr uint64_t MaxScalarAlignment = 16;

/// The alignment a scalar of \p Bytes has, or 0 when its size does not say
/// (the 12 bytes of an i386 long double).
uint64_t scalarAlignment(uint64_t Bytes) {
  return Bytes && Bytes <= MaxScalarAlignment && llvm::isPowerOf2_64(Bytes)
             ? Bytes
             : 0;
}

std::optional<uint64_t> constantAttribute(llvm::DWARFDie Die,
                                          llvm::dwarf::Attribute Attr) {
  if (auto Value = Die.find(Attr))
    return Value->getAsUnsignedConstant();
  return std::nullopt;
}

/// Whether the elements of \p Array, an array type or one of its dimensions,
/// lie apart from each other.
bool hasStride(llvm::DWARFDie Array) {
  return Array.find(llvm::dwarf::DW_AT_byte_stride) ||
         Array.find(llvm::dwarf::DW_AT_bit_stride);
}

/// The elements of one dimension of an array; none when a bound is not a
/// constant or the elements are not contiguous.  A dimension without bounds,
/// a flexible array member, has none.
std::optional<uint64_t> dimensionElements(llvm::DWARFDie Dimension) {
  if (Dimension.getTag() != llvm::dwarf::DW_TAG_subrange_type ||
      hasStride(Dimension))
    return std::nullopt;
  if (auto Value = Dimension.find(llvm::dwarf::DW_AT_count)) {
    const std::optional<int64_t> Elements =
        types::dwarfArrayBound(Dimension, *Value);
    if (!Elements || *Elements < 0)
      return std::nullopt;
    return static_cast<uint64_t>(*Elements);
  }
  auto Upper = Dimension.find(llvm::dwarf::DW_AT_upper_bound);
  if (!Upper)
    return 0;
  const std::optional<int64_t> Last = types::dwarfArrayBound(Dimension, *Upper);
  const std::optional<int64_t> First = types::dwarfArrayLowerBound(Dimension);
  int64_t Span = 0;
  if (!Last || !First || llvm::SubOverflow(*Last, *First, Span) || Span < -1 ||
      Span == INT64_MAX)
    return std::nullopt;
  return static_cast<uint64_t>(Span + 1);
}

/// The elements of \p Array through all its dimensions; none when
/// dimensionElements knows none of one, or the elements are not contiguous.
std::optional<uint64_t> arrayElements(llvm::DWARFDie Array) {
  if (hasStride(Array))
    return std::nullopt;
  uint64_t Count = 1;
  for (llvm::DWARFDie Child : Array.children()) {
    const std::optional<uint64_t> Extent = dimensionElements(Child);
    const std::optional<uint64_t> Elements =
        Extent ? llvm::checkedMulUnsigned(Count, *Extent) : std::nullopt;
    if (!Elements ||
        *Elements > ::neverd::limits::debug::kDWARFLoaderMaxLayoutElements)
      return std::nullopt;
    Count = *Elements;
  }
  return Count;
}

/// The byte offset a DW_AT_data_member_location gives: a constant, or the
/// lone DW_OP_plus_uconst of older producers.  A virtual base's location is
/// an expression that depends on the object.
std::optional<uint64_t> memberLocation(const llvm::DWARFFormValue &Value) {
  if (auto Constant = Value.getAsUnsignedConstant())
    return *Constant;
  if (auto Block = Value.getAsBlock();
      Block && !Block->empty() &&
      (*Block)[0] == llvm::dwarf::DW_OP_plus_uconst) {
    unsigned Length = 0;
    const char *Error = nullptr;
    const uint64_t Offset = llvm::decodeULEB128(
        Block->data() + 1, &Length, Block->data() + Block->size(), &Error);
    if (!Error && 1 + Length == Block->size())
      return Offset;
  }
  return std::nullopt;
}

std::optional<ValueShape> layOut(llvm::DWARFDie Type, uint64_t Base, int Depth,
                                 ValueLayout &Layout);

/// Lays out the members and bases of \p Record at \p Base.
std::optional<ValueShape> layOutRecord(llvm::DWARFDie Record, uint64_t Base,
                                       int Depth, ValueLayout &Layout) {
  const std::optional<uint64_t> Bytes =
      constantAttribute(Record, llvm::dwarf::DW_AT_byte_size);
  if (!Bytes || Record.find(llvm::dwarf::DW_AT_declaration))
    return std::nullopt;
  uint64_t Align = 1;
  bool AlignKnown = true;
  for (llvm::DWARFDie Child : Record.children()) {
    const auto Tag = Child.getTag();
    // A variant part (a Rust enum's) overlays storage the members do not
    // list.
    if (Tag == llvm::dwarf::DW_TAG_variant_part) {
      Layout.LeavesKnown = AlignKnown = false;
      continue;
    }
    if ((Tag != llvm::dwarf::DW_TAG_member &&
         Tag != llvm::dwarf::DW_TAG_inheritance) ||
        Child.find(llvm::dwarf::DW_AT_external) ||
        Child.find(llvm::dwarf::DW_AT_declaration))
      continue;
    std::optional<uint64_t> Offset = 0;
    if (auto Location = Child.find(llvm::dwarf::DW_AT_data_member_location))
      Offset = memberLocation(*Location);
    const llvm::DWARFDie Type =
        Child.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type);
    if (auto Width = constantAttribute(Child, llvm::dwarf::DW_AT_bit_size)) {
      if (!*Width)
        continue;
      // A bit field is an integer of the bytes that hold its bits; its
      // declared type aligns the record.
      ValueLayout Declared;
      const std::optional<ValueShape> Shape =
          layOut(Type, 0, Depth + 1, Declared);
      std::optional<uint64_t> First, Last;
      if (auto Bit =
              constantAttribute(Child, llvm::dwarf::DW_AT_data_bit_offset)) {
        First = *Bit / 8;
        Last = (*Bit + *Width - 1) / 8;
      } else if (Offset && Shape) {
        // DW_AT_bit_offset counts within the storage unit at the member's
        // location.
        First = *Offset;
        Last = *Offset +
               constantAttribute(Child, llvm::dwarf::DW_AT_byte_size)
                   .value_or(Shape->Bytes) -
               1;
      }
      if (!Shape || !First || !Last || *Last >= *Bytes) {
        Layout.LeavesKnown = AlignKnown = false;
        continue;
      }
      Layout.add(Base + *First, *Last - *First + 1, /*Floating=*/false);
      AlignKnown &= Shape->Align != 0;
      Align = std::max(Align, Shape->Align);
      continue;
    }
    if (!Offset) {
      Layout.LeavesKnown = AlignKnown = false;
      continue;
    }
    const std::optional<ValueShape> Shape =
        layOut(Type, Base + *Offset, Depth + 1, Layout);
    if (!Shape || *Offset + Shape->Bytes > *Bytes) {
      Layout.LeavesKnown = AlignKnown = false;
      continue;
    }
    // A member off its alignment is packed; the record's own alignment is
    // then not the largest of its members'.
    AlignKnown &= Shape->Align != 0 && *Offset % Shape->Align == 0;
    Align = std::max(Align, Shape->Align);
  }
  if (auto Explicit = constantAttribute(Record, llvm::dwarf::DW_AT_alignment))
    return ValueShape{*Bytes, *Explicit};
  return ValueShape{*Bytes, AlignKnown && *Bytes % Align == 0 ? Align : 0};
}

/// Lays out the value \p Type describes at \p Base: adds its scalars to
/// \p Layout and returns its size and alignment; none when its size is not
/// described.
std::optional<ValueShape> layOut(llvm::DWARFDie Type, uint64_t Base, int Depth,
                                 ValueLayout &Layout) {
  if (!Type.isValid() ||
      Depth > ::neverd::limits::debug::kDWARFLoaderMaxLayoutDepth) {
    Layout.LeavesKnown = false;
    return std::nullopt;
  }
  const std::optional<uint64_t> Bytes =
      constantAttribute(Type, llvm::dwarf::DW_AT_byte_size);
  switch (Type.getTag()) {
  case llvm::dwarf::DW_TAG_typedef:
  case llvm::dwarf::DW_TAG_const_type:
  case llvm::dwarf::DW_TAG_volatile_type:
  case llvm::dwarf::DW_TAG_restrict_type:
    return layOut(
        Type.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type), Base,
        Depth + 1, Layout);
  case llvm::dwarf::DW_TAG_base_type: {
    const std::optional<uint64_t> Encoding =
        constantAttribute(Type, llvm::dwarf::DW_AT_encoding);
    if (!Bytes || !Encoding)
      break;
    switch (*Encoding) {
    case llvm::dwarf::DW_ATE_float:
      Layout.add(Base, *Bytes, /*Floating=*/true);
      return ValueShape{*Bytes, scalarAlignment(*Bytes)};
    case llvm::dwarf::DW_ATE_complex_float:
      // The real part, then the imaginary part.
      if (*Bytes % 2)
        break;
      Layout.add(Base, *Bytes / 2, /*Floating=*/true);
      Layout.add(Base + *Bytes / 2, *Bytes / 2, /*Floating=*/true);
      return ValueShape{*Bytes, scalarAlignment(*Bytes / 2)};
    case llvm::dwarf::DW_ATE_address:
    case llvm::dwarf::DW_ATE_boolean:
    case llvm::dwarf::DW_ATE_signed:
    case llvm::dwarf::DW_ATE_signed_char:
    case llvm::dwarf::DW_ATE_unsigned:
    case llvm::dwarf::DW_ATE_unsigned_char:
    case llvm::dwarf::DW_ATE_signed_fixed:
    case llvm::dwarf::DW_ATE_unsigned_fixed:
    case llvm::dwarf::DW_ATE_UTF:
    case llvm::dwarf::DW_ATE_UCS:
    case llvm::dwarf::DW_ATE_ASCII:
      Layout.add(Base, *Bytes, /*Floating=*/false);
      return ValueShape{*Bytes, scalarAlignment(*Bytes)};
    default:
      // Decimal floating point and vendor encodings have no class here.
      break;
    }
    break;
  }
  case llvm::dwarf::DW_TAG_enumeration_type:
    if (!Bytes)
      break;
    Layout.add(Base, *Bytes, /*Floating=*/false);
    return ValueShape{*Bytes, scalarAlignment(*Bytes)};
  case llvm::dwarf::DW_TAG_pointer_type:
  case llvm::dwarf::DW_TAG_reference_type:
  case llvm::dwarf::DW_TAG_rvalue_reference_type: {
    const uint64_t Size =
        Bytes.value_or(Type.getDwarfUnit()->getAddressByteSize());
    Layout.add(Base, Size, /*Floating=*/false);
    return ValueShape{Size, scalarAlignment(Size)};
  }
  case llvm::dwarf::DW_TAG_structure_type:
  case llvm::dwarf::DW_TAG_class_type:
  case llvm::dwarf::DW_TAG_union_type:
    return layOutRecord(Type, Base, Depth, Layout);
  case llvm::dwarf::DW_TAG_array_type: {
    if (constantAttribute(Type, llvm::dwarf::DW_AT_GNU_vector).value_or(0))
      break; // Vector lanes are not independent scalar ABI members.
    const std::optional<uint64_t> Count = arrayElements(Type);
    ValueLayout Element;
    const std::optional<ValueShape> Shape =
        layOut(Type.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type),
               0, Depth + 1, Element);
    if (!Count || !Shape || !Shape->Bytes ||
        *Count > UINT64_MAX / Shape->Bytes ||
        (Bytes && *Bytes != *Count * Shape->Bytes))
      break;
    if (!Element.LeavesKnown ||
        *Count * Element.Leaves.size() >
            ::neverd::limits::debug::kDWARFLoaderMaxLayoutLeaves)
      Layout.LeavesKnown = false;
    for (uint64_t I = 0; Layout.LeavesKnown && I < *Count; ++I)
      for (const NdScalarLeaf &Leaf : Element.Leaves)
        Layout.add(Base + I * Shape->Bytes + Leaf.Offset, Leaf.Size,
                   Leaf.Floating);
    return ValueShape{*Count * Shape->Bytes, Shape->Align};
  }
  default:
    break;
  }
  // A value whose layout is not described here keeps its size alone.
  Layout.LeavesKnown = false;
  if (Bytes)
    return ValueShape{*Bytes, 0};
  return std::nullopt;
}

/// The DIE \p Type names through its typedefs and qualifiers.
llvm::DWARFDie unqualifiedType(llvm::DWARFDie Type) {
  for (int Depth = 0;
       Type.isValid() &&
       Depth <= ::neverd::limits::debug::kDWARFLoaderMaxLayoutDepth;
       ++Depth) {
    switch (Type.getTag()) {
    case llvm::dwarf::DW_TAG_typedef:
    case llvm::dwarf::DW_TAG_const_type:
    case llvm::dwarf::DW_TAG_volatile_type:
    case llvm::dwarf::DW_TAG_restrict_type:
      Type = Type.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type);
      continue;
    default:
      return Type;
    }
  }
  return {};
}

/// The bytes of a record of type \p Type, or of an array of them, that is
/// larger than NdType counts; none where an array states no extent.
std::optional<uint64_t> largeObjectBytes(llvm::DWARFDie Type) {
  uint64_t Count = 1;
  for (int Depth = 0;
       Depth <= ::neverd::limits::debug::kDWARFLoaderMaxLayoutDepth; ++Depth) {
    Type = unqualifiedType(Type);
    if (!Type.isValid())
      return std::nullopt;
    if (Type.getTag() != llvm::dwarf::DW_TAG_array_type) {
      const std::optional<uint64_t> Bytes =
          constantAttribute(Type, llvm::dwarf::DW_AT_byte_size);
      return Bytes && *Bytes > UINT16_MAX
                 ? llvm::checkedMulUnsigned(Count, *Bytes)
                 : std::nullopt;
    }
    const std::optional<uint64_t> Elements = arrayElements(Type);
    const std::optional<uint64_t> Product =
        Elements ? llvm::checkedMulUnsigned(Count, *Elements) : std::nullopt;
    if (!Product || !*Product)
      return std::nullopt;
    Count = *Product;
    Type = Type.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type);
  }
  return std::nullopt;
}

/// The language of \p Die's unit where LLVM knows it, whose tests of one take
/// no other.
std::optional<llvm::dwarf::SourceLanguage> knownLanguage(llvm::DWARFDie Die) {
  const std::optional<uint64_t> Language = Die.getLanguage();
  if (!Language || *Language > llvm::dwarf::DW_LANG_hi_user ||
      llvm::dwarf::LanguageString(static_cast<unsigned>(*Language)).empty())
    return std::nullopt;
  return static_cast<llvm::dwarf::SourceLanguage>(*Language);
}

/// How a call passes the record \p Type describes, which is a record or a
/// complex number: C passes its records as their bytes; C++ says so for
/// each class (DW_AT_calling_convention), by reference for one with a
/// non-trivial copy constructor or destructor.  Rust's own ABI passes some
/// records as separate scalars where `extern "C"` passes their bytes, and
/// the debug information does not say which a function uses.
NdRecordPassing recordPassing(llvm::DWARFDie Type) {
  const auto Source = knownLanguage(Type);
  if (!Source)
    return NdRecordPassing::Unknown;
  const bool CFamily = llvm::dwarf::isC(*Source) ||
                       llvm::dwarf::isCPlusPlus(*Source) ||
                       *Source == llvm::dwarf::DW_LANG_ObjC_plus_plus;
  if (!CFamily)
    return NdRecordPassing::Unknown;
  if (Type.getTag() == llvm::dwarf::DW_TAG_base_type)
    return constantAttribute(Type, llvm::dwarf::DW_AT_encoding) ==
                   llvm::dwarf::DW_ATE_complex_float
               ? NdRecordPassing::Complex
               : NdRecordPassing::Unknown;
  if (llvm::dwarf::isC(*Source))
    return NdRecordPassing::ByValue;
  const std::optional<uint64_t> Convention =
      constantAttribute(Type, llvm::dwarf::DW_AT_calling_convention);
  if (Convention == llvm::dwarf::DW_CC_pass_by_value)
    return NdRecordPassing::ByValue;
  if (Convention == llvm::dwarf::DW_CC_pass_by_reference)
    return NdRecordPassing::ByReference;
  return NdRecordPassing::Unknown;
}

/// Describes how a call passes the record argument or result \p Type, whose
/// type \p Die names: its scalars, alignment and passing.
void describeRecordPassing(llvm::DWARFDie Die, NdType &Type) {
  if (Type.Kind != NdTypeKind::Struct || Type.IsEnum)
    return;
  const llvm::DWARFDie Record = unqualifiedType(Die);
  if (!Record.isValid())
    return;
  ValueLayout Layout;
  const std::optional<ValueShape> Shape = layOut(Record, 0, 0, Layout);
  if (!Shape || Shape->Bytes != Type.Size)
    return;
  if (Layout.LeavesKnown && !Layout.Leaves.empty()) {
    std::stable_sort(Layout.Leaves.begin(), Layout.Leaves.end(),
                     [](const NdScalarLeaf &L, const NdScalarLeaf &R) {
                       return L.Offset < R.Offset;
                     });
    Type.ScalarLeaves = std::move(Layout.Leaves);
  }
  if (Shape->Align <= UINT16_MAX)
    Type.Alignment = static_cast<uint16_t>(Shape->Align);
  Type.Passing = recordPassing(Record);
}

/// Whether code in the language of \p Die's unit follows the platform's C
/// calling convention: C, C++ and Objective-C do, and Rust does for the
/// scalars it passes.
bool platformConvention(llvm::DWARFDie Die) {
  const auto Source = knownLanguage(Die);
  return Source &&
         (llvm::dwarf::isC(*Source) || llvm::dwarf::isCPlusPlus(*Source) ||
          *Source == llvm::dwarf::DW_LANG_ObjC_plus_plus ||
          *Source == llvm::dwarf::DW_LANG_Rust);
}

/// Whether \p Type is the type of what has none stated: GNU as gives every
/// function of a source file one without a name.  C++'s std::nullptr_t, which
/// has the same tag, has a name.
bool isUnstatedType(llvm::DWARFDie Type) {
  return Type.isValid() &&
         Type.getTag() == llvm::dwarf::DW_TAG_unspecified_type &&
         !Type.getShortName();
}

/// Whether \p Subprogram records its signature, itself or where its
/// declaration or abstract instance does: a return type, a prototype, a
/// parameter or `...`.
bool describesOwnSignature(llvm::DWARFDie Subprogram) {
  if (Subprogram.findRecursively(llvm::dwarf::DW_AT_prototyped))
    return true;
  if (const auto Type = Subprogram.findRecursively(llvm::dwarf::DW_AT_type);
      Type &&
      !isUnstatedType(Subprogram.getAttributeValueAsReferencedDie(*Type)))
    return true;
  return !listedParameters(Subprogram).empty();
}

/// Whether any subprogram of the unit under \p Root records its signature.
/// A unit built with line tables only records none, whatever its functions
/// take and return.
bool unitDescribesSignatures(llvm::DWARFDie Root) {
  std::vector<llvm::DWARFDie> Pending{Root};
  while (!Pending.empty()) {
    const llvm::DWARFDie Die = Pending.back();
    Pending.pop_back();
    for (llvm::DWARFDie Child : Die.children()) {
      if (Child.getTag() != llvm::dwarf::DW_TAG_subprogram)
        Pending.push_back(Child);
      else if (describesOwnSignature(Child))
        return true;
    }
  }
  return false;
}

/// Whether bit 0 of a label among \p Machine's code tells its instruction set:
/// Thumb from ARM, a compressed one of MIPS from the other.
bool labelsTellInstructionSet(llvm::Triple::ArchType Machine) {
  switch (Machine) {
  case llvm::Triple::arm:
  case llvm::Triple::armeb:
  case llvm::Triple::thumb:
  case llvm::Triple::thumbeb:
  case llvm::Triple::mips:
  case llvm::Triple::mipsel:
  case llvm::Triple::mips64:
  case llvm::Triple::mips64el:
    return true;
  default:
    return false;
  }
}

/// Whether a structure or union of the unit \p Root may declare functions or
/// objects among its members, as those of other languages than C do.
bool recordsDeclare(llvm::DWARFDie Root) {
  const auto Language = knownLanguage(Root);
  return !Language || !llvm::dwarf::isC(*Language);
}

/// Whether an entry of \p Unit can name one of another unit: by its offset in
/// .debug_info, or by the signature of a type unit.
bool mayNameOtherUnits(const llvm::DWARFUnit &Unit) {
  const llvm::DWARFAbbreviationDeclarationSet *Declarations =
      Unit.getAbbreviations();
  return Declarations && llvm::any_of(*Declarations, [](const auto &Entry) {
           return llvm::any_of(Entry.attributes(), [](const auto &Attribute) {
             return Attribute.Form == llvm::dwarf::DW_FORM_ref_addr ||
                    Attribute.Form == llvm::dwarf::DW_FORM_ref_sig8 ||
                    Attribute.Form == llvm::dwarf::DW_FORM_indirect;
           });
         });
}

bool ofGoUnit(llvm::DWARFDie Die) {
  return Die.getLanguage() == llvm::dwarf::DW_LANG_Go;
}

/// The kind Go's DWARF gives an interface type (DW_AT_go_kind, reflect's
/// Interface).
constexpr uint64_t kGoKindInterface = 20;

/// Whether the Go formal parameter \p Param is one of its function's results,
/// which Go lists among the parameters, marked DW_AT_variable_parameter.  An
/// out-of-line copy marks it on the abstract parameter it refers to.
bool goResult(llvm::DWARFDie Param) {
  return llvm::dwarf::toUnsigned(
             Param.findRecursively(llvm::dwarf::DW_AT_variable_parameter), 0) !=
         0;
}

/// Whether \p Die is of a Go unit compiled with the register ABI: Go's
/// compiler records "regabi" among the flags that DW_AT_producer lists after
/// the version and a semicolon.
bool goRegisterABIUnit(llvm::DWARFDie Die) {
  llvm::DWARFUnit *Unit = Die.getDwarfUnit();
  if (!Unit)
    return false;
  const char *Producer = llvm::dwarf::toString(
      Unit->getUnitDIE(false).find(llvm::dwarf::DW_AT_producer), nullptr);
  if (!Producer)
    return false;
  llvm::SmallVector<llvm::StringRef, 4> Flags;
  llvm::StringRef(Producer).split(';').second.split(Flags, ' ', -1, false);
  return llvm::is_contained(Flags, "regabi");
}

/// Whether some piece of the Go parameter \p Param is in a register at
/// \p Entry.  Go's register ABI passes a value of several words one word to
/// a register; its ABI0 passes every value on the stack.
bool goEntersInRegister(llvm::DWARFDie Param, va_t Entry) {
  auto Locations = Param.getLocations(llvm::dwarf::DW_AT_location);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    return false;
  }
  llvm::DWARFUnit *Unit = Param.getDwarfUnit();
  for (const auto &Location : *Locations) {
    if (Location.Range &&
        !(Location.Range->valid() && Location.Range->LowPC <= Entry &&
          Entry < Location.Range->HighPC))
      continue;
    llvm::StringRef Raw(reinterpret_cast<const char *>(Location.Expr.data()),
                        Location.Expr.size());
    llvm::DataExtractor Data(Raw, Unit->isLittleEndian(),
                             Unit->getAddressByteSize());
    llvm::DWARFExpression Expression(Data, Unit->getAddressByteSize(),
                                     Unit->getFormat());
    for (const auto &Op : Expression) {
      if (Op.isError())
        break;
      if ((Op.getCode() >= llvm::dwarf::DW_OP_reg0 &&
           Op.getCode() <= llvm::dwarf::DW_OP_reg31) ||
          Op.getCode() == llvm::dwarf::DW_OP_regx)
        return true;
    }
  }
  return false;
}

/// Whether the Go function \p Die, entered at \p Entry, takes its
/// parameters by Go's register ABI: code of a unit built with it that the
/// compiler compiled from a .go file or generated (`<autogenerated>`), but
/// not an ABI0 wrapper it generates for assembly to call, whose inputs are
/// on the stack, nor an assembly routine, such as the C entry `main` the
/// runtime defines, whose DWARF lists none of its parameters.
bool goRegisterABIFunction(llvm::DWARFDie Die, va_t Entry) {
  if (!ofGoUnit(Die) || !goRegisterABIUnit(Die))
    return false;
  const std::string File =
      Die.getDeclFile(llvm::DILineInfoSpecifier::FileLineInfoKind::RawValue);
  if (llvm::StringRef(File).ends_with(".go"))
    return true;
  if (!llvm::StringRef(File).ends_with("<autogenerated>"))
    return false;
  bool Inputs = false;
  for (const llvm::DWARFDie &Child : Die.children())
    if (Child.getTag() == llvm::dwarf::DW_TAG_formal_parameter &&
        !goResult(Child)) {
      if (goEntersInRegister(Child, Entry))
        return true;
      Inputs = true;
    }
  return !Inputs;
}
} // namespace

TypeRef DWARFDebugContext::Impl::convertDwarfType(llvm::DWARFDie Die, int Depth,
                                                  bool CompleteValue) const {
  if (!Die.isValid() ||
      Depth > ::neverd::limits::debug::
                  kDWARFLoaderDWARFDebugContextImplConvertDwarfTypeDepthLimit)
    return CompleteValue ? nullptr : NdType::makeInt(4);

  if (CompleteValue && !completeValueAttributes(Die))
    return nullptr;

  auto Tag = Die.getTag();
  switch (Tag) {
  case llvm::dwarf::DW_TAG_base_type: {
    auto SizeAttr = Die.find(llvm::dwarf::DW_AT_byte_size);
    auto Encoding = Die.find(llvm::dwarf::DW_AT_encoding);
    if (CompleteValue) {
      const auto Bytes =
          SizeAttr ? SizeAttr->getAsUnsignedConstant() : std::nullopt;
      const auto Enc =
          Encoding ? Encoding->getAsUnsignedConstant() : std::nullopt;
      if (!Bytes || !Enc ||
          (*Bytes != 1 && *Bytes != 2 && *Bytes != 4 && *Bytes != 8) ||
          (*Enc != llvm::dwarf::DW_ATE_boolean &&
           *Enc != llvm::dwarf::DW_ATE_signed &&
           *Enc != llvm::dwarf::DW_ATE_signed_char &&
           *Enc != llvm::dwarf::DW_ATE_unsigned &&
           *Enc != llvm::dwarf::DW_ATE_unsigned_char &&
           *Enc != llvm::dwarf::DW_ATE_float) ||
          (*Enc == llvm::dwarf::DW_ATE_float && *Bytes < 4))
        return nullptr;
    }
    uint16_t Sz = SizeAttr ? static_cast<uint16_t>(
                                 SizeAttr->getAsUnsignedConstant().value_or(4))
                           : 4;
    if (Encoding) {
      auto Enc = Encoding->getAsUnsignedConstant().value_or(0);
      if (Enc == llvm::dwarf::DW_ATE_float)
        return NdType::makeFloat(Sz);
      // Go's complex64 and complex128 are a real and an imaginary part too.
      if (Enc == llvm::dwarf::DW_ATE_complex_float && (Sz == 8 || Sz == 16) &&
          (recordPassing(Die) == NdRecordPassing::Complex || ofGoUnit(Die)) &&
          !llvm::StringRef(Die.getShortName() ? Die.getShortName() : "")
               .contains("long")) {
        auto T = NdType::makeComplex(Sz / 2);
        describeRecordPassing(Die, *T);
        return T;
      }
      // A complex number, decimal floating point and vendor encodings are
      // neither integers nor binary floating point: a record of their size,
      // which C cannot spell from it and conventions place by its parts.
      if (Enc == llvm::dwarf::DW_ATE_complex_float ||
          Enc == llvm::dwarf::DW_ATE_imaginary_float ||
          Enc == llvm::dwarf::DW_ATE_decimal_float ||
          Enc >= llvm::dwarf::DW_ATE_lo_user) {
        auto T = std::make_shared<NdType>();
        T->Kind = NdTypeKind::Struct;
        T->Size = Sz;
        return T;
      }
      bool IsSigned = (Enc == llvm::dwarf::DW_ATE_signed ||
                       Enc == llvm::dwarf::DW_ATE_signed_char);
      auto Int = NdType::makeInt(Sz, IsSigned);
      // LP64 has two eight-byte integers, long and long long, and int64_t
      // names long there.  What the source declares long long keeps that
      // spelling, eight bytes on every data model; otherwise a vector of it,
      // or a callback that takes it, is another type than the source's.
      // long keeps the fixed-width spelling, since long is four bytes on
      // LLP64.
      if (Sz == 8 && (Enc == llvm::dwarf::DW_ATE_signed ||
                      Enc == llvm::dwarf::DW_ATE_unsigned))
        if (const char *Name = Die.getShortName();
            Name && llvm::StringRef(Name).contains("long long"))
          Int->SourceName = IsSigned ? "long long" : "unsigned long long";
      return Int;
    }
    return NdType::makeInt(Sz);
  }
  case llvm::dwarf::DW_TAG_pointer_type:
  case llvm::dwarf::DW_TAG_reference_type:
  case llvm::dwarf::DW_TAG_rvalue_reference_type: {
    auto PointeeDie =
        Die.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type);
    auto PT = PointeeDie.isValid() ? convertDwarfType(PointeeDie, Depth + 1)
                                   : NdType::makeVoid();
    // A pointer is as wide as its unit's addresses unless it says otherwise:
    // four bytes on i386 and 32-bit ARM, where a parameter after it is the
    // next slot's.
    TypeRef Pointer = NdType::makePtr(PT);
    const auto Bytes = Die.find(llvm::dwarf::DW_AT_byte_size);
    const uint64_t Size =
        Bytes ? Bytes->getAsUnsignedConstant().value_or(0)
              : (Die.getDwarfUnit() ? Die.getDwarfUnit()->getAddressByteSize()
                                    : 0);
    if (CompleteValue) {
      if (Size != 4 && Size != 8)
        return nullptr;
      if (const auto AddressClass = Die.find(llvm::dwarf::DW_AT_address_class);
          AddressClass && AddressClass->getAsUnsignedConstant() != 0)
        return nullptr;
    }
    if (Size == 4 || Size == 8)
      Pointer->Size = static_cast<uint16_t>(Size);
    return Pointer;
  }
  case llvm::dwarf::DW_TAG_typedef:
  case llvm::dwarf::DW_TAG_const_type:
  case llvm::dwarf::DW_TAG_volatile_type:
  case llvm::dwarf::DW_TAG_restrict_type: {
    auto Ref = Die.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type);
    if (!Ref.isValid())
      return CompleteValue ? nullptr : NdType::makeVoid();
    auto Target = convertDwarfType(Ref, Depth + 1, CompleteValue);
    if (CompleteValue && Target && Target->IsUnion)
      if (const auto A = Die.find(llvm::dwarf::DW_AT_alignment);
          A && A->getAsUnsignedConstant() != Target->Alignment)
        return nullptr;
    if (Target && Target->IsUnion && Target->SourceName.empty() &&
        Tag == llvm::dwarf::DW_TAG_typedef)
      if (const auto *Name = Die.getName(llvm::DINameKind::ShortName))
        Target->SourceName = Name;
    // A Go interface's record is runtime.iface for every interface; the
    // typedef names which interface it is (`main.Shape`), as its runtime
    // type and its itabs do (goInterfaceMethods).
    if (Target && Tag == llvm::dwarf::DW_TAG_typedef && ofGoUnit(Die) &&
        constantAttribute(Die, llvm::dwarf::DW_AT_GO_kind) == kGoKindInterface)
      if (const auto *Name = Die.getName(llvm::DINameKind::ShortName)) {
        auto Named = std::make_shared<NdType>(*Target);
        Named->TypedefName = Name;
        return Named;
      }
    return Target;
  }
  case llvm::dwarf::DW_TAG_array_type: {
    const bool Vector =
        constantAttribute(Die, llvm::dwarf::DW_AT_GNU_vector).value_or(0);
    auto ElemDie =
        Die.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type);
    auto Elem = ElemDie.isValid()
                    ? convertDwarfType(ElemDie, Depth + 1, CompleteValue)
                : CompleteValue ? nullptr
                                : NdType::makeInt(1, false);
    if (!Elem)
      return nullptr;
    if (CompleteValue) {
      bool HasDimension = false;
      for (const auto Child : Die.children())
        if (!completeValueAttributes(Child))
          return nullptr;
        else
          HasDimension |= Child.getTag() == llvm::dwarf::DW_TAG_subrange_type;
      const auto Count = arrayElements(Die);
      if (Vector || !HasDimension || !Count || !*Count || !Elem->Size ||
          *Count > UINT16_MAX / Elem->Size)
        return nullptr;
      const auto Bytes = static_cast<uint16_t>(*Count * Elem->Size);
      if (auto Stated = Die.find(llvm::dwarf::DW_AT_byte_size);
          Stated && Stated->getAsUnsignedConstant() != Bytes)
        return nullptr;
      return NdType::makeArray(Elem, static_cast<uint32_t>(*Count), Bytes);
    }
    if (Vector) {
      const auto Lane = unqualifiedType(ElemDie);
      if (!Lane.isValid())
        return nullptr;
      const auto Encoding =
          constantAttribute(Lane, llvm::dwarf::DW_AT_encoding);
      if (Lane.getTag() != llvm::dwarf::DW_TAG_base_type || !Encoding ||
          (*Encoding != llvm::dwarf::DW_ATE_signed &&
           *Encoding != llvm::dwarf::DW_ATE_unsigned &&
           *Encoding != llvm::dwarf::DW_ATE_signed_char &&
           *Encoding != llvm::dwarf::DW_ATE_unsigned_char &&
           *Encoding != llvm::dwarf::DW_ATE_float))
        return nullptr;
      const auto Elements = arrayElements(Die);
      if (!Elements || !*Elements || *Elements > UINT32_MAX ||
          !ElemDie.isValid() ||
          (Elem->Kind != NdTypeKind::Int && Elem->Kind != NdTypeKind::Float) ||
          !llvm::isPowerOf2_64(*Elements) || !Elem->Size ||
          *Elements > UINT16_MAX / Elem->Size)
        return nullptr;
      const auto Bytes = static_cast<uint16_t>(*Elements * Elem->Size);
      if (auto Stated = constantAttribute(Die, llvm::dwarf::DW_AT_byte_size);
          Stated && *Stated != Bytes)
        return nullptr;
      return NdType::makeVector(Elem, static_cast<uint32_t>(*Elements), Bytes);
    }
    // The first child is the outermost dimension.  An array holds no known
    // number of elements where one of them does not state its own, or where
    // more lies between two elements.
    llvm::SmallVector<uint32_t, 2> Dimensions;
    for (const auto Child : Die.children()) {
      const uint64_t Count = dimensionElements(Child).value_or(0);
      Dimensions.push_back(Count <= UINT32_MAX ? static_cast<uint32_t>(Count)
                                               : 0);
    }
    if (Dimensions.empty() || hasStride(Die) ||
        Depth + Dimensions.size() >
            ::neverd::limits::debug::
                kDWARFLoaderDWARFDebugContextImplConvertDwarfTypeDepthLimit)
      return NdType::makeArray(Elem, 0, 0);
    for (const uint32_t Count : llvm::reverse(Dimensions)) {
      const uint16_t Bytes = boundedTypeSize(uint64_t(Count) * Elem->Size);
      Elem = NdType::makeArray(Elem, Count, Bytes);
    }
    return Elem;
  }
  case llvm::dwarf::DW_TAG_structure_type:
  case llvm::dwarf::DW_TAG_class_type:
  case llvm::dwarf::DW_TAG_union_type: {
    auto T = std::make_shared<NdType>();
    T->Kind = NdTypeKind::Struct;
    if (Die.getName(llvm::DINameKind::ShortName)) {
      llvm::raw_string_ostream Name(T->SourceName);
      llvm::dumpTypeQualifiedName(Die, Name);
    }
    auto Sz = Die.find(llvm::dwarf::DW_AT_byte_size);
    T->Size = boundedTypeSize(Sz ? Sz->getAsUnsignedConstant().value_or(0) : 0);
    T->IsUnion = Tag == llvm::dwarf::DW_TAG_union_type;
    // Go passes a record as its scalars or its bytes whatever its members
    // (abi-internal.md), so its layout is complete as C's is; how a call
    // passes it is Go's convention's to say, not C's.
    const bool Go = ofGoUnit(Die);
    if (CompleteValue) {
      if (Die.find(llvm::dwarf::DW_AT_declaration) || !Sz ||
          Sz->getAsUnsignedConstant() != T->Size ||
          (recordPassing(Die) != NdRecordPassing::ByValue && !Go))
        return nullptr;
      std::vector<TypeRef> Fields;
      std::vector<uint16_t> Offsets;
      for (const auto Child : Die.children()) {
        if (Child.getTag() == llvm::dwarf::DW_TAG_variant_part ||
            Child.getTag() == llvm::dwarf::DW_TAG_inheritance)
          return nullptr;
        if (Child.getTag() != llvm::dwarf::DW_TAG_member ||
            Child.find(llvm::dwarf::DW_AT_external) ||
            Child.find(llvm::dwarf::DW_AT_declaration))
          continue;
        if (!completeValueAttributes(Child) ||
            Child.find(llvm::dwarf::DW_AT_bit_size) ||
            Child.find(llvm::dwarf::DW_AT_bit_offset) ||
            Child.find(llvm::dwarf::DW_AT_data_bit_offset) ||
            Fields.size() >=
                ::neverd::limits::debug::kDWARFLoaderMaxLayoutElements)
          return nullptr;
        const auto Location =
            Child.find(llvm::dwarf::DW_AT_data_member_location);
        // DWARF union members at zero may omit DW_AT_data_member_location.
        const auto Offset = Location     ? memberLocation(*Location)
                            : T->IsUnion ? std::optional<uint64_t>(0)
                                         : std::nullopt;
        if (!Offset || *Offset > T->Size)
          return nullptr;
        Fields.push_back(
            convertDwarfType(declaredTypeDie(Child), Depth + 1, true));
        Offsets.push_back(static_cast<uint16_t>(*Offset));
        if (T->IsUnion) {
          const char *Name = Child.getName(llvm::DINameKind::ShortName);
          T->FieldDisplayNames.emplace_back(Name ? Name : "");
        }
      }
      if (T->IsUnion) {
        const auto Alignment = Die.find(llvm::dwarf::DW_AT_alignment);
        // A packed and a natural union may both omit DW_AT_alignment and
        // have identical member DIEs. Their o32 argument positions differ.
        if (!Alignment || Alignment->getAsUnsignedConstant() != 8)
          return nullptr;
        T->Alignment = 8;
        T->Passing = NdRecordPassing::ByValue;
        T->FieldDisplayTypes = std::move(Fields);
        T->FieldDisplayOffsets = std::move(Offsets);
        return T->setUnionValueLayout() ? T : nullptr;
      }
      const unsigned PointerBytes = Die.getDwarfUnit()->getAddressByteSize();
      const auto Natural = NdType::makeStruct(std::move(Fields), PointerBytes);
      if (!Natural || Natural->Size != T->Size ||
          Natural->FieldOffsets != Offsets)
        return nullptr;
      if (const auto Align = Die.find(llvm::dwarf::DW_AT_alignment);
          Align && Align->getAsUnsignedConstant() != Natural->Alignment)
        return nullptr;
      T->Fields = std::move(Natural->Fields);
      T->FieldOffsets = std::move(Natural->FieldOffsets);
      T->Alignment = Natural->Alignment;
      T->Passing = Go ? NdRecordPassing::Unknown : NdRecordPassing::ByValue;
    }
    return T;
  }
  case llvm::dwarf::DW_TAG_subroutine_type: {
    const auto Return = resolveDeclaredType(Die);
    auto T = NdType::makeFunc(
        Return.TheStatus == DeclaredTypeResolution::Status::Found
            ? convertDwarfType(Return.TypeDie, Depth + 1)
        : Return.TheStatus == DeclaredTypeResolution::Status::Absent
            ? NdType::makeVoid()
            : nullptr);
    if (auto Convention = Die.find(llvm::dwarf::DW_AT_calling_convention))
      T->FunctionConvention = types::dwarfCallingConvention(
          Convention->getAsUnsignedConstant().value_or(0));
    for (auto Child : Die.children()) {
      if (Child.getTag() == llvm::dwarf::DW_TAG_unspecified_parameters) {
        T->FunctionVariadic = true;
        continue;
      }
      if (Child.getTag() == llvm::dwarf::DW_TAG_formal_parameter) {
        auto ParamDie = declaredTypeDie(Child);
        T->ParamTypes.push_back(ParamDie.isValid()
                                    ? convertDwarfType(ParamDie, Depth + 1)
                                    : nullptr);
      }
    }
    return T;
  }
  case llvm::dwarf::DW_TAG_enumeration_type: {
    if (CompleteValue)
      return nullptr;
    auto Sz = Die.find(llvm::dwarf::DW_AT_byte_size);
    uint16_t S =
        Sz ? static_cast<uint16_t>(Sz->getAsUnsignedConstant().value_or(4)) : 4;
    return NdType::makeInt(S);
  }
  default:
    return CompleteValue ? nullptr : NdType::makeInt(4);
  }
}

/// The declaration owns its mutable types, including nested member, pointer
/// and callback types. DWARF conversion bounds the graph before it gets here.
static TypeRef copySignatureType(const TypeRef &Type) {
  if (!Type)
    return nullptr;
  auto Copy = std::make_shared<NdType>(*Type);
  Copy->Pointee = copySignatureType(Type->Pointee);
  Copy->ElemType = copySignatureType(Type->ElemType);
  Copy->RetType = copySignatureType(Type->RetType);
  for (auto &Field : Copy->Fields)
    Field = copySignatureType(Field);
  if (Copy->IsUnion)
    for (auto &Alternative : Copy->FieldDisplayTypes)
      Alternative = copySignatureType(Alternative);
  for (auto &Param : Copy->ParamTypes)
    Param = copySignatureType(Param);
  return Copy;
}

TypeRef
DWARFDebugContext::Impl::signatureType(llvm::DWARFDie Die,
                                       RecordSignatureTypes &Records) const {
  const auto Record = unqualifiedType(Die);
  if (Record.isValid() &&
      (Record.getTag() == llvm::dwarf::DW_TAG_structure_type ||
       Record.getTag() == llvm::dwarf::DW_TAG_class_type ||
       Record.getTag() == llvm::dwarf::DW_TAG_union_type)) {
    // The declared DIE includes the qualifier chain that complete conversion
    // validates. A referenced type may belong to a different unit.
    const auto Key = std::make_pair(Die.getDwarfUnit(), Die.getOffset());
    if (const auto It = Records.find(Key); It != Records.end())
      return copySignatureType(It->second);
    if (auto Complete = convertDwarfType(Die, 0, true)) {
      describeRecordPassing(Die, *Complete);
      Records.try_emplace(Key, Complete);
      return Complete;
    }
  }
  // A display type may retain a name and size without a complete value
  // graph. Source ABI owners must still reject that incomplete evidence.
  auto Type = convertDwarfType(Die);
  if (Type)
    describeRecordPassing(Die, *Type);
  return Type;
}

DWARFDebugContext::Impl::DeclaredTypeResolution
DWARFDebugContext::Impl::resolveDeclaredType(llvm::DWARFDie Die) {
  using Resolution = DeclaredTypeResolution;
  std::vector<llvm::DWARFDie> Active;
  std::function<Resolution(llvm::DWARFDie, unsigned)> Resolve =
      [&](llvm::DWARFDie Current, unsigned Depth) -> Resolution {
    if (!Current.isValid() ||
        Depth >
            ::neverd::limits::debug::
                kDWARFLoaderDWARFDebugContextImplResolveDeclaredTypeResolveDepthLimit)
      return {Resolution::Status::Malformed, {}};
    if (std::find(Active.begin(), Active.end(), Current) != Active.end())
      return {Resolution::Status::Malformed, {}};
    Active.push_back(Current);

    Resolution Result;
    dwarf_loader_detail::ReturnTypeProvenanceStatus Merged =
        dwarf_loader_detail::ReturnTypeProvenanceStatus::Unspecified;
    const auto merge = [&](Resolution Candidate, bool FromProvenance) {
      using Provenance = dwarf_loader_detail::ReturnTypeProvenanceStatus;
      Provenance CandidateStatus = Provenance::Unspecified;
      if (Candidate.TheStatus == Resolution::Status::Malformed)
        CandidateStatus = Provenance::Malformed;
      else if (Candidate.TheStatus == Resolution::Status::Found)
        CandidateStatus = Provenance::Value;
      else if (FromProvenance)
        CandidateStatus = Provenance::NoValue;
      const bool SameType = Result.TheStatus != Resolution::Status::Found ||
                            Candidate.TheStatus != Resolution::Status::Found ||
                            Result.TypeDie == Candidate.TypeDie;
      Merged = dwarf_loader_detail::mergeReturnTypeProvenance(
          Merged, CandidateStatus, SameType);
      if (Merged == Provenance::Malformed) {
        Result = {Resolution::Status::Malformed, {}};
        return;
      }
      if (Candidate.TheStatus == Resolution::Status::Found &&
          Result.TheStatus == Resolution::Status::Absent)
        Result = std::move(Candidate);
    };

    const StrictAttributeLookup Type =
        strictAttribute(Current, llvm::dwarf::DW_AT_type);
    if (Type.TheStatus == StrictAttributeLookup::Status::Malformed) {
      Active.pop_back();
      return {Resolution::Status::Malformed, {}};
    }
    if (Type.TheStatus == StrictAttributeLookup::Status::Found) {
      const llvm::DWARFDie Referenced =
          Current.getAttributeValueAsReferencedDie(Type.Value);
      merge(Referenced.isValid()
                ? Resolution{Resolution::Status::Found, Referenced}
                : Resolution{Resolution::Status::Malformed, {}},
            false);
    }
    for (const llvm::dwarf::Attribute Provenance :
         {llvm::dwarf::DW_AT_specification,
          llvm::dwarf::DW_AT_abstract_origin}) {
      const StrictAttributeLookup Attribute =
          strictAttribute(Current, Provenance);
      if (Attribute.TheStatus == StrictAttributeLookup::Status::Malformed) {
        Active.pop_back();
        return {Resolution::Status::Malformed, {}};
      }
      if (Attribute.TheStatus == StrictAttributeLookup::Status::Absent)
        continue;
      const llvm::DWARFDie Referenced =
          Current.getAttributeValueAsReferencedDie(Attribute.Value);
      merge(Referenced.isValid()
                ? Resolve(Referenced, Depth + 1)
                : Resolution{Resolution::Status::Malformed, {}},
            true);
    }

    Active.pop_back();
    return Result;
  };
  return Resolve(Die, 0);
}

// A direct, in-unit reference to the C prototype, without a second source
// of signature information. A concrete copy can still change its inputs.
static llvm::DWARFDie inheritedCPrototype(llvm::DWARFDie Die) {
  using namespace llvm::dwarf;
  const auto Origin =
      Die.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
  if (!Origin || Origin.getDwarfUnit() != Die.getDwarfUnit() ||
      Origin.getTag() != DW_TAG_subprogram || Origin.find(DW_AT_declaration) ||
      Origin.find(DW_AT_specification) || Origin.find(DW_AT_abstract_origin) ||
      Origin.find(DW_AT_calling_convention) || Die.find(DW_AT_name) ||
      Die.find(DW_AT_specification) || Die.find(DW_AT_calling_convention) ||
      toUnsigned(Die.find(DW_AT_prototyped), 1) != 1 ||
      toUnsigned(Origin.find(DW_AT_prototyped), 0) != 1)
    return {};
  return Origin;
}

// Use the CU address index rather than a full debug import: a selection
// of one function should not materialize every DIE in a kernel.
static std::vector<va_t>
embeddedCDefinitions(const BinaryImage &Image, std::span<const va_t> Entries,
                     llvm::function_ref<bool(va_t, llvm::DWARFDie)> Matches,
                     llvm::function_ref<bool(va_t, llvm::DWARFDie,
                                             llvm::StringRef, llvm::StringRef)>
                         MatchesCopy = nullptr) {
  if (Entries.empty() || !Image.isELF() || Image.IsRelocatable ||
      Image.Raw.empty() || !Image.BytePatchRanges.empty())
    return {};

  llvm::DenseMap<va_t, const Symbol *> Symbols;
  for (va_t Entry : Entries)
    Symbols.try_emplace(Entry, nullptr);
  for (const Symbol &S : Image.Symbols) {
    if (!S.IsFunc || S.IsSection || S.IsBoundaryGuess ||
        S.Origin != NameOrigin::Stated)
      continue;
    auto It = Symbols.find(S.Addr);
    if (It == Symbols.end())
      continue;
    const Symbol *Old = It->second;
    if (!S.Size || S.Name.empty() || !Image.isCodeRange(S.Addr, S.Size) ||
        (Old && (S.Name != Old->Name || S.Size != Old->Size)))
      Symbols.erase(It);
    else
      It->second = &S;
  }
  if (Symbols.empty())
    return {};

  llvm::StringMap<std::unique_ptr<llvm::MemoryBuffer>> Sections;
  for (const Section &S : Image.Sections) {
    llvm::StringRef Name(S.Name);
    if (!Name.consume_front(".") || !Name.starts_with("debug_"))
      continue;
    if (!S.FileSz || S.FileOff > Image.Raw.size() ||
        S.FileSz > Image.Raw.size() - S.FileOff || Sections.count(Name))
      return {};
    const auto Data =
        llvm::ArrayRef<uint8_t>(Image.Raw).slice(S.FileOff, S.FileSz);
    Sections[Name] =
        llvm::MemoryBuffer::getMemBuffer(llvm::toStringRef(Data), Name, false);
  }
  if (!Sections.count("debug_info") || !Sections.count("debug_abbrev") ||
      !Sections.count("debug_aranges"))
    return {};

  const uint8_t Width = Image.is64Bit() ? 8 : 4;
  const bool Little = archLittleEndian(Image.Arch);
  bool Failed = false;
  auto Report = [&](llvm::Error E) {
    Failed = true;
    llvm::consumeError(std::move(E));
  };
  const auto Bytes = Sections["debug_aranges"]->getBuffer();
  llvm::DWARFDataExtractor Data(Bytes, Little, Width);
  llvm::DenseSet<uint64_t> Units;
  llvm::DWARFDebugArangeSet Set;
  for (uint64_t Off = 0; Off < Bytes.size();) {
    if (auto E = Set.extract(Data, &Off, Report)) {
      Report(std::move(E));
      return {};
    }
    if (Failed || Set.getHeader().AddrSize != Width || Set.getHeader().SegSize)
      return {};
    for (const auto &Range : Set.descriptors()) {
      auto It = llvm::lower_bound(Entries, Range.Address);
      if (It != Entries.end() && *It - Range.Address < Range.Length) {
        Units.insert(Set.getCompileUnitDIEOffset());
        break;
      }
    }
  }

  auto Reader =
      llvm::DWARFContext::create(Sections, Width, Little, Report, Report);
  dwarf_loader_detail::SubprogramExtentRegistry Extents;
  std::vector<va_t> Found;
  for (uint64_t Offset : Units) {
    auto *Unit = Reader->getCompileUnitForOffset(Offset);
    if (!Unit || Unit->getOffset() != Offset ||
        Unit->getAddressByteSize() != Width)
      return {};
    if (auto E = Unit->tryExtractDIEsIfNeeded(false)) {
      Report(std::move(E));
      return {};
    }
    const auto Root = Unit->getUnitDIE();
    if (Failed || !Root)
      return {};
    const auto Language = knownLanguage(Root);
    if (!Language || !llvm::dwarf::isC(*Language))
      continue;
    for (auto Die : Root.children()) {
      if (Die.getTag() != llvm::dwarf::DW_TAG_subprogram)
        continue;
      llvm::SmallVector<dwarf_loader_detail::SubprogramRange, 2> Ranges;
      if (Die.find(llvm::dwarf::DW_AT_ranges)) {
        auto Parts = Die.getAddressRanges();
        if (!Parts) {
          Report(Parts.takeError());
          return {};
        }
        for (const auto &Part : *Parts) {
          if (!Part.valid())
            return {};
          if (Part.LowPC < Part.HighPC)
            Ranges.emplace_back(Part.LowPC, Part.HighPC);
        }
        if (Ranges.empty())
          continue;
      } else {
        uint64_t Low, High, SectionIndex;
        if (!Die.getLowAndHighPC(Low, High, SectionIndex) || Low >= High)
          continue;
        Ranges.emplace_back(Low, High);
      }
      // A split C definition starts with its entry extent, not necessarily
      // its lowest address. Check all parts for conflicts, but never grant
      // the entry's contract to a separately named cold fragment.
      const auto [Low, High] = Ranges.front();
      Extents.insert(Low, Ranges);
      const Symbol *S = Symbols.lookup(Low);
      if (!S || S->Size != High - Low ||
          Die.find(llvm::dwarf::DW_AT_declaration) ||
          Die.find(llvm::dwarf::DW_AT_entry_pc))
        continue;
      const char *Name = Die.getName(llvm::DINameKind::ShortName);
      if (!Name || !*Name)
        continue;
      if (Name != S->Name &&
          (!MatchesCopy || llvm::StringRef(Name).contains('.') ||
           !MatchesCopy(Low, Die, Name, S->Name)))
        continue;
      if (Matches(Low, Die))
        Found.push_back(Low);
    }
  }
  if (Failed)
    return {};
  Extents.finalize();
  std::erase_if(Found, [&](va_t Entry) { return Extents.isAmbiguous(Entry); });
  return Found;
}

// The spelling identifies a candidate, not a prototype. A specialized
// definition can keep the abstract result while dropping parameters.
static bool inheritsConstantCopyResult(llvm::DWARFDie Die, llvm::StringRef Name,
                                       llvm::StringRef Symbol) {
  return constantPropagationParent(Symbol) == Name &&
         !Die.find(llvm::dwarf::DW_AT_type) && inheritedCPrototype(Die);
}

std::vector<va_t>
DWARFDebugContext::embeddedVoidDefinitions(const BinaryImage &Image,
                                           std::span<const va_t> Entries) {
  return embeddedCDefinitions(
      Image, Entries,
      [](va_t, llvm::DWARFDie Die) {
        return Impl::resolveDeclaredType(Die).TheStatus ==
                   Impl::DeclaredTypeResolution::Status::Absent &&
               describesOwnSignature(Die);
      },
      [](va_t, llvm::DWARFDie Die, llvm::StringRef Name,
         llvm::StringRef Symbol) {
        return inheritsConstantCopyResult(Die, Name, Symbol);
      });
}

std::vector<va_t> DWARFDebugContext::embeddedIntegerDefinitions(
    const BinaryImage &Image, std::span<const va_t> Entries, uint16_t Bytes,
    bool IncludeConstantCopies) {
  return embeddedCDefinitions(
      Image, Entries,
      [Bytes](va_t, llvm::DWARFDie Die) {
        const auto Type = Impl::resolveDeclaredType(Die);
        if (Type.TheStatus != Impl::DeclaredTypeResolution::Status::Found)
          return false;
        const auto Result = Impl::classifyReturnValue(Type.TypeDie);
        return Result.Kind == AuthenticatedReturnKind::Integer &&
               Result.Size == Bytes;
      },
      [IncludeConstantCopies](va_t, llvm::DWARFDie Die, llvm::StringRef Name,
                              llvm::StringRef Symbol) {
        return IncludeConstantCopies &&
               inheritsConstantCopyResult(Die, Name, Symbol);
      });
}

std::vector<va_t> DWARFDebugContext::embeddedParameterlessDefinitions(
    const BinaryImage &Image, std::span<const va_t> Entries) {
  return embeddedCDefinitions(Image, Entries, [](va_t, llvm::DWARFDie Die) {
    // No children alone is insufficient (line tables, K&R declarations,
    // and concrete instances inheriting their declaration's parameters).
    using namespace llvm::dwarf;
    if (toUnsigned(Die.find(DW_AT_prototyped), 0) != 1 ||
        Die.find(DW_AT_abstract_origin) || Die.find(DW_AT_specification) ||
        Impl::resolveDeclaredType(Die).TheStatus ==
            Impl::DeclaredTypeResolution::Status::Malformed)
      return false;
    return llvm::none_of(Die.children(), [](llvm::DWARFDie Child) {
      return Child.getTag() == DW_TAG_formal_parameter ||
             Child.getTag() == DW_TAG_unspecified_parameters;
    });
  });
}

llvm::DWARFDie
DWARFDebugContext::Impl::declaredTypeDie(llvm::DWARFDie Die) const {
  // A DIE's own type stands.  The out-of-line copy of an inlined function
  // names its parameters only by DW_AT_abstract_origin, and a static data
  // member's definition its declaration only by DW_AT_specification.
  if (const llvm::DWARFDie Own =
          Die.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type))
    return Own;
  const DeclaredTypeResolution Declared = resolveDeclaredType(Die);
  return Declared.TheStatus == DeclaredTypeResolution::Status::Found
             ? Declared.TypeDie
             : llvm::DWARFDie();
}

/// Whether the formals the concrete function \p Die lists are those of the
/// abstract instance it was made from, in the instance's order.  It may leave
/// some out: a constructor of a class with virtual bases lists `__vtt_parm`
/// only where it takes one.  GCC lists what the code of a changed copy still
/// takes ahead of what it dropped, and a formal it took apart twice.
static bool listsFormalsInOrder(llvm::DWARFDie Die) {
  using namespace llvm::dwarf;
  const auto Origin =
      Die.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
  if (!Origin)
    return true;
  const auto Formals = listedParameters(Origin);
  auto Next = Formals.begin();
  const auto End = Formals.end();
  for (const llvm::DWARFDie Child : listedParameters(Die)) {
    if (Child.getTag() != DW_TAG_formal_parameter)
      continue;
    const auto Formal =
        Child.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
    if (!Formal)
      continue;
    while (Next != End && *Next != Formal)
      ++Next;
    if (Next == End)
      return false;
    ++Next;
  }
  return true;
}

bool DWARFDebugContext::Impl::changedParameters(llvm::DWARFDie Die,
                                                uint64_t Section,
                                                va_t Entry) const {
  using namespace llvm::dwarf;
  constexpr uint64_t Linked = llvm::object::SectionedAddress::UndefSection;
  if (ChangedCopies && (ChangedCopies->contains({Section, Entry}) ||
                        ChangedCopies->contains({Linked, Entry})))
    return true;
  // A function that "does not obey standard calling conventions": LLVM's
  // mark on one it dropped or promoted arguments of.  Its abstract instance
  // carries the mark where it was inlined too.
  return toUnsigned(Die.findRecursively(DW_AT_calling_convention),
                    DW_CC_normal) == DW_CC_nocall ||
         !listsFormalsInOrder(Die);
}

// GCC can emit a concrete out-of-line copy of an inlined C function.
// Use the prototype only if every concrete formal names the corresponding
// abstract formal. Equal arity alone doesn't exclude a specialized clone.
static bool hasOrderedCPrototype(llvm::DWARFDie Die) {
  using namespace llvm::dwarf;
  if (!Die.find(DW_AT_abstract_origin))
    return !Die.find(DW_AT_specification) &&
           !Die.find(DW_AT_calling_convention) &&
           toUnsigned(Die.find(DW_AT_prototyped), 0) == 1;

  const auto Origin = inheritedCPrototype(Die);
  if (!Origin)
    return false;
  auto Parameter = [](llvm::DWARFDie D) {
    return D.getTag() == DW_TAG_formal_parameter ||
           D.getTag() == DW_TAG_unspecified_parameters;
  };
  const auto Concrete = llvm::make_filter_range(Die.children(), Parameter);
  const auto Abstract = llvm::make_filter_range(Origin.children(), Parameter);
  return std::equal(Concrete.begin(), Concrete.end(), Abstract.begin(),
                    Abstract.end(),
                    [](llvm::DWARFDie Copy, llvm::DWARFDie Formal) {
                      return Formal.getTag() == DW_TAG_formal_parameter &&
                             Copy.getTag() == DW_TAG_formal_parameter &&
                             !Formal.find(DW_AT_artificial) &&
                             !Formal.find(DW_AT_specification) &&
                             !Formal.find(DW_AT_abstract_origin) &&
                             !Copy.find(DW_AT_specification) &&
                             Copy.getAttributeValueAsReferencedDie(
                                 DW_AT_abstract_origin) == Formal;
                    });
}

bool DWARFDebugContext::Impl::visitIntegerParameters(
    llvm::DWARFDie Die, unsigned Word, ParameterForm Form,
    llvm::function_ref<bool(llvm::DWARFDie, uint16_t, bool)> Visit) {
  using namespace llvm::dwarf;
  using Status = Impl::DeclaredTypeResolution::Status;
  using Kind = AuthenticatedReturnKind;
  if (!hasOrderedCPrototype(Die))
    return false;
  const auto Result = Impl::resolveDeclaredType(Die);
  if (Result.TheStatus == Status::Malformed)
    return false;
  if (Result.TheStatus == Status::Found) {
    const auto R = Impl::classifyReturnValue(Result.TypeDie);
    if (!(R.Kind == Kind::Integer && R.Size <= 8) &&
        !(R.Kind == Kind::Pointer && R.Size == Word))
      return false;
  }
  // Only the i386 location check below can prove a multiword stack
  // argument. Narrow integer members can leave alignment bytes inside
  // a stack word. These contribute to the ABI extent, not to a field.
  // Require natural offsets throughout and no unaccounted tail.
  const unsigned MaxIntegerBytes =
      Form == ParameterForm::I386Regparm ? 2 * Word : Word;
  // Only a complete byte array proves the full extent of an overlaid
  // record. Narrow integer alternatives alone do not certify its tail.
  const auto Natural = [](llvm::DWARFDie D, unsigned Bytes) {
    const auto A = D.find(DW_AT_alignment);
    return !A || A->getAsUnsignedConstant() == Bytes;
  };
  const auto ByteArray = [&](llvm::DWARFDie Array, unsigned Size) {
    if (Array.getTag() != DW_TAG_array_type ||
        !completeValueAttributes(Array) || Array.find(DW_AT_GNU_vector) ||
        hasStride(Array) || !llvm::hasSingleElement(Array.children()))
      return false;
    if (auto Bytes = Array.find(DW_AT_byte_size);
        Bytes && Bytes->getAsUnsignedConstant() != Size)
      return false;
    const auto Dim = *Array.children().begin();
    if (!completeValueAttributes(Dim) || dimensionElements(Dim) != Size ||
        (Dim.find(DW_AT_count) && Dim.find(DW_AT_upper_bound)))
      return false;
    if (auto Lower = Dim.find(DW_AT_lower_bound);
        Lower && types::dwarfArrayBound(Dim, *Lower) != 0)
      return false;
    const auto Element = resolveDeclaredType(Array);
    if (Element.TheStatus != Status::Found)
      return false;
    const auto T = unqualifiedType(Element.TypeDie);
    if (!T || T.getTag() != DW_TAG_base_type || !Natural(T, 1) ||
        !Natural(Element.TypeDie, 1) ||
        constantAttribute(T, DW_AT_byte_size) != 1)
      return false;
    const auto Encoding = constantAttribute(T, DW_AT_encoding);
    return Encoding == DW_ATE_signed_char || Encoding == DW_ATE_unsigned_char;
  };
  auto WordRecord = [&](llvm::DWARFDie Param, llvm::DWARFDie Type,
                        unsigned Size) {
    if (Form != ParameterForm::I386Regparm || Size <= MaxIntegerBytes ||
        Size % Word)
      return false;
    const auto Record = unqualifiedType(Type);
    if (!Record || Record.find(DW_AT_declaration))
      return false;
    const bool Union = Record.getTag() == DW_TAG_union_type;
    if (Union) {
      if (!Natural(Param, Word) || !Natural(Type, Word) ||
          !Natural(Record, Word))
        return false;
    } else if (Record.getTag() != DW_TAG_structure_type)
      return false;
    bool HasArray = false, HasWord = false;
    unsigned Offset = 0;
    bool Pointers = false;
    for (auto Field : Record.children()) {
      if (Field.getTag() != DW_TAG_member || Field.find(DW_AT_bit_size) ||
          Field.find(DW_AT_bit_offset) || Field.find(DW_AT_data_bit_offset))
        return false;
      const auto T = resolveDeclaredType(Field);
      if (T.TheStatus != Status::Found)
        return false;
      const auto Value = classifyReturnValue(T.TypeDie);
      const bool Pointer = Value.Kind == Kind::Pointer && Value.Size == Word;
      const bool Integer = Value.Kind == Kind::Integer &&
                           Value.Size <= MaxIntegerBytes &&
                           llvm::isPowerOf2_64(Value.Size);
      if (Union) {
        if (auto Loc = Field.find(DW_AT_data_member_location);
            Loc && memberLocation(*Loc) != 0)
          return false;
        const auto Member = unqualifiedType(T.TypeDie);
        const unsigned Alignment = Integer ? Value.Size : 1;
        if (!Member || !completeValueAttributes(Field) ||
            Field.find(DW_AT_declaration) || Field.find(DW_AT_external) ||
            !Natural(Field, Alignment) || !Natural(T.TypeDie, Alignment) ||
            !Natural(Member, Alignment))
          return false;
        if (Integer && Value.Size <= Word &&
            Member.getTag() == DW_TAG_base_type &&
            constantAttribute(Member, DW_AT_encoding) != DW_ATE_address)
          HasWord |= Value.Size == Word;
        else if (!HasArray && ByteArray(Member, Size))
          HasArray = true;
        else
          return false;
        continue;
      }
      if ((!Integer && !Pointer) || (Offset && Pointers != Pointer))
        return false;
      Offset = llvm::alignTo(Offset, std::min<unsigned>(Value.Size, Word));
      if (constantAttribute(Field, DW_AT_data_member_location) != Offset ||
          Value.Size > Size - Offset)
        return false;
      Pointers = Pointer;
      Offset += Value.Size;
    }
    return Union ? HasArray && HasWord : Offset == Size;
  };
  for (auto Child : Die.children()) {
    if (Child.getTag() == DW_TAG_unspecified_parameters)
      return false;
    if (Child.getTag() != DW_TAG_formal_parameter)
      continue;
    const auto T = Impl::resolveDeclaredType(Child);
    if (Child.find(DW_AT_artificial) || T.TheStatus != Status::Found)
      return false;
    const auto V = Impl::classifyReturnValue(T.TypeDie);
    // A separate FP bank invalidates the positional correspondence.
    // Only a consumer that proves every piece may accept split integers.
    const bool Pointer = V.Kind == Kind::Pointer && V.Size == Word;
    if (!Pointer &&
        !(V.Kind == Kind::Integer && V.Size <= MaxIntegerBytes &&
          llvm::isPowerOf2_64(V.Size)) &&
        !(V.Kind == Kind::Aggregate && WordRecord(Child, T.TypeDie, V.Size)))
      return false;
    if (!Visit(Child, V.Size, Pointer))
      return false;
  }
  return true;
}

static bool entryLocationIs(llvm::DWARFDie Die, llvm::dwarf::Attribute Attr,
                            va_t Entry, llvm::ArrayRef<uint8_t> Expression) {
  auto Locations = Die.getLocations(Attr);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    return false;
  }
  bool Found = false;
  for (const auto &L : *Locations) {
    if (L.Range && !(L.Range->LowPC <= Entry && Entry < L.Range->HighPC))
      continue;
    if (!llvm::equal(L.Expr, Expression))
      return false;
    Found = true;
  }
  return Found;
}

namespace {
static llvm::DWARFDie directType(llvm::DWARFDie D) {
  return D ? D.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type)
           : llvm::DWARFDie{};
}

static bool baseEncoding(llvm::DWARFDie T, unsigned Bytes, unsigned Encoding) {
  using namespace llvm::dwarf;
  return T && T.getTag() == DW_TAG_base_type &&
         toUnsigned(T.find(DW_AT_byte_size), 0) == Bytes &&
         toUnsigned(T.find(DW_AT_encoding), 0) == Encoding;
}

static llvm::ArrayRef<uint8_t> i386CallExpr(llvm::DWARFDie D,
                                            llvm::dwarf::Attribute A) {
  if (const auto Value = D.find(A))
    if (const auto Data = Value->getAsBlock())
      return *Data;
  return llvm::ArrayRef<uint8_t>{};
}

static llvm::DWARFDie i386Field(llvm::DWARFDie Record, uint32_t Offset,
                                bool AllowDisjointBits = false) {
  using namespace llvm::dwarf;
  if (!Record || Record.getTag() != DW_TAG_structure_type ||
      Record.find(DW_AT_declaration) ||
      uint64_t(Offset) + 4 > toUnsigned(Record.find(DW_AT_byte_size), 0))
    return {};
  llvm::DWARFDie Found;
  for (auto M : Record.children()) {
    if (M.getTag() != DW_TAG_member)
      continue;
    const auto At = M.find(DW_AT_data_member_location);
    // DWARF 5 bit fields can omit a byte position entirely. An unrelated
    // one is harmless only when its complete bit interval is disjoint.
    if (AllowDisjointBits &&
        (M.find(DW_AT_data_bit_offset) || M.find(DW_AT_bit_offset) ||
         M.find(DW_AT_bit_size))) {
      const auto Bit = constantAttribute(M, DW_AT_data_bit_offset);
      const auto Width = constantAttribute(M, DW_AT_bit_size);
      const auto Size = toUnsigned(Record.find(DW_AT_byte_size), 0);
      const uint64_t Begin = uint64_t(Offset) * 8;
      if (At || M.find(DW_AT_bit_offset) || !Bit || !Width || !*Width ||
          Size > UINT32_MAX || *Bit >= Size * 8 || *Width > Size * 8 - *Bit ||
          (*Bit < Begin + 32 && Begin < *Bit + *Width))
        return {};
      continue;
    }
    const auto Field = At ? memberLocation(*At) : std::nullopt;
    if (!Field)
      return {};
    if (*Field != Offset)
      continue;
    if (Found || M.find(DW_AT_bit_size) || M.find(DW_AT_bit_offset) ||
        M.find(DW_AT_data_bit_offset))
      return {};
    Found = M;
  }
  return Found;
}

// The return and the split integer must belong to this member, not just
// to the outer function. Resolve only the two displacements proved by LowIR.
static llvm::DWARFDie i386Member(llvm::DWARFDie Object, uint32_t Offset,
                                 bool AllowDisjointBits = false) {
  using namespace llvm::dwarf;
  const auto Pointer = unqualifiedType(directType(Object));
  if (!Pointer || Pointer.getTag() != DW_TAG_pointer_type ||
      toUnsigned(Pointer.find(DW_AT_byte_size), 4) != 4)
    return {};
  return i386Field(unqualifiedType(directType(Pointer)), Offset,
                   AllowDisjointBits);
}

// Some optimized C functions describe a stack record by just the member
// loaded into ECX. A later home by itself could be a spill. Require the
// same member on the dispatch edge, as a CFA-relative call target and in
// the record's piece list. The other call operand must read a separate
// declared member; an unlocated piece is not an operand.
static bool i386DispatchedRecord(llvm::DWARFDie Die, llvm::DWARFDie Param,
                                 va_t Entry, uint16_t Bytes) {
  using namespace llvm::dwarf;
  const auto Formal = listedParameters(Die);
  if (Formal.size() != 2 || Formal.back() != Param)
    return false;
  llvm::DWARFDie Call;
  llvm::SmallVector<llvm::DWARFDie, 4> Scopes{Die};
  while (!Scopes.empty())
    for (auto D : Scopes.pop_back_val().children()) {
      if (D.getTag() == DW_TAG_lexical_block)
        Scopes.push_back(D);
      if (D.getTag() != DW_TAG_call_site || D.find(DW_AT_call_origin))
        continue;
      if (Call || D.find(DW_AT_call_tail_call) ||
          D.find(DW_AT_call_target_clobbered))
        return false;
      Call = D;
    }
  if (!Call)
    return false;
  const auto PC = toAddress(Call.find(DW_AT_call_return_pc));
  uint64_t Begin, End, Section;
  if (!PC || !Die.getLowAndHighPC(Begin, End, Section) || Begin != Entry ||
      *PC <= Entry || *PC >= End ||
      !entryLocationIs(Die, DW_AT_frame_base, *PC, {DW_OP_call_frame_cfa}))
    return false;
  // A single nonnegative SLEB byte and a whole aligned stack word.
  const auto FieldLoad = [Bytes](llvm::ArrayRef<uint8_t> E) {
    return E.size() == 3 && E[0] == DW_OP_fbreg && E[1] < 0x40 &&
           E[1] % 4 == 0 && E[1] + 4 <= Bytes && E[2] == DW_OP_deref;
  };
  const auto Target = i386CallExpr(Call, DW_AT_call_target);
  if (!FieldLoad(Target))
    return false;
  llvm::ArrayRef<uint8_t> Context;
  bool Forward = false;
  for (auto Arg : Call.children()) {
    if (Arg.getTag() != DW_TAG_call_site_parameter)
      return false;
    const auto Reg = i386CallExpr(Arg, DW_AT_location);
    const auto V = i386CallExpr(Arg, DW_AT_call_value);
    if (Reg.size() != 1)
      return false;
    if (Reg[0] == DW_OP_reg0 && Context.empty() && FieldLoad(V))
      Context = V;
    else if (Reg[0] == DW_OP_reg2 && !Forward) {
      const uint8_t Incoming[] = {DW_OP_entry_value, 1, DW_OP_reg0};
      if (!llvm::equal(V, Incoming) &&
          !(V.size() == 2 && !V[1] &&
            (V[0] == DW_OP_breg3 || V[0] == DW_OP_breg6 ||
             V[0] == DW_OP_breg7) &&
            entryLocationIs(Formal.front(), DW_AT_location, *PC,
                            {uint8_t(DW_OP_reg0 + V[0] - DW_OP_breg0)})))
        return false;
      Forward = true;
    } else
      return false;
  }
  if (!Forward || Context.empty() || Context[1] == Target[1])
    return false;
  const auto Record = unqualifiedType(directType(Param));
  const auto Pointer =
      unqualifiedType(directType(i386Field(Record, Target[1])));
  const auto Data = unqualifiedType(directType(i386Field(Record, Context[1])));
  if (!Pointer || Pointer.getTag() != DW_TAG_pointer_type || !Data ||
      Data.getTag() != DW_TAG_pointer_type)
    return false;
  const auto Method = unqualifiedType(directType(Pointer));
  if (!Method || Method.getTag() != DW_TAG_subroutine_type ||
      !hasOrderedCPrototype(Method))
    return false;
  const auto Args = listedParameters(Method);
  if (Args.size() != 2 || unqualifiedType(directType(Args.front())) != Data ||
      unqualifiedType(directType(Args.back())) !=
          unqualifiedType(directType(Formal.front())))
    return false;
  // The register piece must end where the matching CFA piece starts.
  // Do not replace a conflicting entry location or fill any holes.
  auto Locations = Param.getLocations(DW_AT_location);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    return false;
  }
  const auto Piece = [&](bool Stack) {
    llvm::SmallVector<uint8_t, 12> E;
    if (Target[1])
      E.append({DW_OP_piece, Target[1]});
    if (Stack)
      E.append({DW_OP_fbreg, Target[1]});
    else
      E.push_back(DW_OP_reg1);
    E.append({DW_OP_piece, 4});
    if (unsigned Tail = Bytes - Target[1] - 4) {
      uint8_t Buf[10];
      E.push_back(DW_OP_piece);
      const auto Count = llvm::encodeULEB128(Tail, Buf);
      E.append(Buf, Buf + Count);
    }
    return E;
  };
  const auto InReg = Piece(false), InStack = Piece(true);
  va_t Previous = Entry;
  bool Dispatch = false;
  for (const auto &L : *Locations) {
    if (!L.Range || L.Range->LowPC <= Entry || L.Range->LowPC < Previous ||
        L.Range->LowPC >= L.Range->HighPC || L.Range->HighPC > End)
      return false;
    if (!llvm::equal(L.Expr, InReg)) {
      if (Dispatch || !llvm::equal(L.Expr, InStack) ||
          L.Range->LowPC != Previous || Previous > *PC ||
          L.Range->HighPC <= *PC ||
          !entryLocationIs(Formal.front(), DW_AT_location, Previous - 1,
                           {DW_OP_reg2}))
        return false;
      Dispatch = true;
    }
    Previous = L.Range->HighPC;
  }
  return Dispatch;
}

// A sole explicit EAX operand sourced from a nonvolatile register.
static unsigned i386SavedArgument(llvm::DWARFDie Call) {
  using namespace llvm::dwarf;
  unsigned Base = 0;
  for (auto P : Call.children()) {
    if (Base || P.getTag() != DW_TAG_call_site_parameter ||
        !llvm::equal(i386CallExpr(P, DW_AT_location),
                     std::array{uint8_t(DW_OP_reg0)}))
      return 0;
    const auto V = i386CallExpr(P, DW_AT_call_value);
    if (V.size() != 2 || V[1] ||
        (V[0] != DW_OP_breg3 && V[0] != DW_OP_breg6 && V[0] != DW_OP_breg7))
      return 0;
    Base = V[0] - DW_OP_breg0;
  }
  return Base;
}

// Some compilers omit the split argument in the call-site DIE. Accept
// only a concrete inline copy of the same prototype. The origin identifies
// each saved value, even when the inline formals are listed in reverse.
static bool i386PairMethod(llvm::DWARFDie Die, llvm::DWARFDie Scope,
                           llvm::DWARFDie Call, va_t Entry, va_t PC,
                           uint64_t Target,
                           DWARFDebugContext::I386MethodLookup Lookup) {
  using namespace llvm::dwarf;
  const auto Origin =
      Die.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
  uint64_t Begin, End, Section;
  if (!Origin || Scope.getTag() != DW_TAG_inlined_subroutine ||
      Scope.getAttributeValueAsReferencedDie(DW_AT_abstract_origin) != Origin ||
      Scope.find(DW_AT_specification) || Scope.find(DW_AT_ranges) ||
      !Scope.getLowAndHighPC(Begin, End, Section) || End != PC ||
      Begin >= End || toAddress(Scope.find(DW_AT_entry_pc)) != Begin)
    return false;
  const auto Formal = listedParameters(Origin);
  const auto Result = unqualifiedType(directType(Origin));
  if (Formal.size() != 2 || (!baseEncoding(Result, 8, DW_ATE_signed) &&
                             !baseEncoding(Result, 8, DW_ATE_unsigned)))
    return false;
  llvm::DWARFDie Receiver, Pair;
  for (auto A : listedParameters(Scope)) {
    if (A.getTag() != DW_TAG_formal_parameter || A.find(DW_AT_type) ||
        A.find(DW_AT_specification) || A.find(DW_AT_artificial))
      return false;
    const auto Ref = A.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
    if (Ref == Formal[0] && !Receiver)
      Receiver = A;
    else if (Ref == Formal[1] && !Pair)
      Pair = A;
    else
      return false;
  }
  if (!Receiver || !Pair)
    return false;

  const unsigned Base = i386SavedArgument(Call);
  if (!Base || !entryLocationIs(Receiver, DW_AT_location, Begin,
                                {uint8_t(DW_OP_reg0 + Base)}))
    return false;
  std::array<uint64_t, 3> Saved{x86reg::generalReg(Base)};
  if (Saved[0] == Target)
    return false;
  for (unsigned Low : {3u, 6u, 7u}) {
    if (Low == Base)
      continue;
    const unsigned High = 3 + 6 + 7 - Base - Low;
    if (entryLocationIs(Pair, DW_AT_location, Begin,
                        {uint8_t(DW_OP_reg0 + Low), DW_OP_piece, 4,
                         uint8_t(DW_OP_reg0 + High), DW_OP_piece, 4})) {
      Saved[1] = x86reg::generalReg(Low);
      Saved[2] = x86reg::generalReg(High);
      break;
    }
  }
  if (!Saved[1])
    return false;
  const auto Path = Lookup(Entry, Begin, PC, Target, Saved);
  if (!Path)
    return false;
  const auto Table = i386Member(Formal[0], Path->front());
  const auto Field = i386Member(Table, Path->back());
  const auto Pointer = unqualifiedType(directType(Field));
  if (!Pointer || Pointer.getTag() != DW_TAG_pointer_type ||
      toUnsigned(Pointer.find(DW_AT_byte_size), 4) != 4)
    return false;
  const auto Method = unqualifiedType(directType(Pointer));
  if (!Method || Method.getTag() != DW_TAG_subroutine_type ||
      !hasOrderedCPrototype(Method) ||
      unqualifiedType(directType(Method)) != Result)
    return false;
  return llvm::equal(Formal, listedParameters(Method), [](auto A, auto B) {
    return B.getTag() == DW_TAG_formal_parameter && !B.find(DW_AT_artificial) &&
           unqualifiedType(directType(A)) == unqualifiedType(directType(B));
  });
}

static llvm::DWARFDie i386VisitorPointer(llvm::DWARFDie P) {
  using namespace llvm::dwarf;
  const auto T = unqualifiedType(directType(P));
  if (!T || T.getTag() != DW_TAG_pointer_type ||
      toUnsigned(T.find(DW_AT_byte_size), 4) != 4 ||
      (P.getTag() != DW_TAG_formal_parameter && P.getTag() != DW_TAG_member &&
       P.getTag() != DW_TAG_variable) ||
      P.find(DW_AT_artificial))
    return {};
  return T;
}

static llvm::DWARFDie i386VisitorCursorType(llvm::DWARFDie Fn,
                                            llvm::DWARFDie Data) {
  using namespace llvm::dwarf;
  const auto Context = i386VisitorPointer(Data);
  const auto Method = unqualifiedType(directType(i386VisitorPointer(Fn)));
  if (!Context || !Method || Method.getTag() != DW_TAG_subroutine_type ||
      !hasOrderedCPrototype(Method) ||
      !baseEncoding(unqualifiedType(directType(Method)), 1, DW_ATE_boolean))
    return {};
  const auto Args = listedParameters(Method);
  if (Args.size() != 2 || i386VisitorPointer(Args[1]) != Context)
    return {};
  return i386VisitorPointer(Args[0]);
}

// A visitor can dispatch visit(T *) and next(T *) through the same
// saved table. Both need the same single argument. Keep both typed
// offsets; instruction order does not identify the loaded member.
static std::optional<std::array<int8_t, 2>>
i386CursorMethods(llvm::DWARFDie Pointer, llvm::DWARFDie Item) {
  using namespace llvm::dwarf;
  const auto Record = unqualifiedType(directType(Pointer));
  if (!Record || Record.getTag() != DW_TAG_structure_type)
    return std::nullopt;
  std::optional<int8_t> Visit, Next;
  for (auto Member : Record.children()) {
    if (Member.getTag() != DW_TAG_member)
      continue;
    const auto Method = unqualifiedType(directType(i386VisitorPointer(Member)));
    if (!Method || Method.getTag() != DW_TAG_subroutine_type ||
        !hasOrderedCPrototype(Method) || Method.find(DW_AT_abstract_origin))
      continue;
    const auto Args = listedParameters(Method);
    if (Args.size() != 1 || i386VisitorPointer(Args[0]) != Item)
      continue;
    const bool ReturnsItem = Method.find(DW_AT_type).has_value();
    if (ReturnsItem && unqualifiedType(directType(Method)) != Item)
      continue;
    auto &Slot = ReturnsItem ? Next : Visit;
    const auto Offset = constantAttribute(Member, DW_AT_data_member_location);
    if (Slot || !Offset || *Offset % 4 ||
        *Offset > std::numeric_limits<int8_t>::max() ||
        i386Field(Record, *Offset) != Member)
      return std::nullopt;
    Slot = int8_t(*Offset);
  }
  if (!Visit || !Next)
    return std::nullopt;
  return std::array{*Visit, *Next};
}

// GCC can describe only the cursor when both the target and the second
// operand are loaded from a callback record. Require the concrete cursor
// to have the first formal's type and location. The binder checks both
// member offsets and the base register against the actual dispatch.
static DWARFDebugContext::I386RegisterForward
i386RecordVisitor(llvm::DWARFDie Die, llvm::DWARFDie Scope, llvm::DWARFDie Call,
                  va_t Entry, va_t PC) {
  using namespace llvm::dwarf;
  const DWARFDebugContext::I386RegisterForward Reject{Entry, InvalidVA};
  const auto Operand = [](llvm::DWARFDie Site) {
    if (Site.find(DW_AT_call_origin) || Site.find(DW_AT_call_tail_call) ||
        Site.find(DW_AT_call_target) || Site.find(DW_AT_call_target_clobbered))
      return 0u;
    return i386SavedArgument(Site);
  };
  const auto Cursor = Operand(Call);
  if (!Cursor)
    return Reject;
  // A second inlined predicate can be split around a shared exit.
  // Require the transfer and return to fall inside one concrete part.
  auto Parts = Scope.getAddressRanges();
  if (!Parts) {
    llvm::consumeError(Parts.takeError());
    return Reject;
  }
  bool Covered = false;
  for (const auto &R : *Parts) {
    if (!R.valid())
      return Reject;
    if (R.LowPC < PC && PC < R.HighPC) {
      if (Covered || R.LowPC < Entry)
        return Reject;
      Covered = true;
    }
  }
  if (!Covered)
    return Reject;
  const bool Inline = Scope != Die;
  const auto Origin = Inline ? inheritedCPrototype(Scope) : Die;
  if (Inline && (Scope.getTag() != DW_TAG_inlined_subroutine || !Origin ||
                 Scope.find(DW_AT_type)))
    return Reject;
  const auto Typed = [&](llvm::DWARFDie P) {
    if (!Inline)
      return P;
    // Inline formals may be reversed. Resolve by identity, not position.
    const auto Ref = P.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
    if (!Ref || Ref.getTag() != P.getTag() || Ref.getParent() != Origin ||
        P.find(DW_AT_type) || P.find(DW_AT_artificial) ||
        P.find(DW_AT_specification))
      return llvm::DWARFDie{};
    return Ref;
  };
  const auto Holds = [&](llvm::DWARFDie P, unsigned Reg) {
    return entryLocationIs(P, DW_AT_location, PC, {uint8_t(DW_OP_reg0 + Reg)});
  };
  if (Inline && !Origin.find(DW_AT_type)) {
    // A void inline loop can use a local method table rather than a
    // callback-data parameter. The same saved cursor must be explicit
    // at both calls and must agree with the live formal's type.
    llvm::DWARFDie Item;
    unsigned Sites = 0;
    for (auto Child : Scope.children()) {
      if (Child.getTag() == DW_TAG_call_site) {
        if (Operand(Child) != Cursor || ++Sites > 2)
          return Reject;
      } else if (Child.getTag() == DW_TAG_formal_parameter &&
                 Holds(Child, Cursor)) {
        if (Item)
          return Reject;
        Item = i386VisitorPointer(Typed(Child));
        if (!Item)
          return Reject;
      }
    }
    if (Sites != 2 || !Item)
      return Reject;
    auto Forward = Reject;
    for (auto V : Scope.children()) {
      if (V.getTag() != DW_TAG_variable)
        continue;
      const auto Slots = i386CursorMethods(i386VisitorPointer(Typed(V)), Item);
      if (!Slots)
        continue;
      for (unsigned Reg : {3u, 6u, 7u}) {
        if (Reg == Cursor || !Holds(V, Reg))
          continue;
        if (Forward.CursorRegister)
          return Reject;
        Forward = {Entry,
                   x86reg::RDX,
                   false,
                   uint8_t(x86reg::generalReg(Cursor)),
                   Slots->front(),
                   0,
                   uint8_t(x86reg::generalReg(Reg)),
                   Slots->back()};
      }
    }
    return Forward;
  }
  if (Inline &&
      !baseEncoding(unqualifiedType(directType(Origin)), 1, DW_ATE_boolean))
    return Reject;
  constexpr int8_t Target = 0, Context = 4;
  unsigned Record = 0;
  llvm::DWARFDie CursorType;
  for (auto P : listedParameters(Scope)) {
    const auto T = Typed(P);
    if (!T)
      return Reject;
    const auto Type =
        i386VisitorCursorType(i386Member(T, Target), i386Member(T, Context));
    if (!Type)
      continue;
    for (unsigned Reg : {3u, 6u, 7u}) {
      if (Reg == Cursor || !Holds(P, Reg))
        continue;
      if (Record)
        return Reject;
      Record = Reg;
      CursorType = Type;
    }
  }
  if (!Record || (Inline && !llvm::any_of(listedParameters(Die), [&](auto P) {
                    return Holds(P, Record);
                  })))
    return Reject;
  for (auto V : Scope.children()) {
    if (V.getTag() != (Inline ? DW_TAG_formal_parameter : DW_TAG_variable))
      continue;
    if (unqualifiedType(directType(Typed(V))) == CursorType && Holds(V, Cursor))
      return {Entry,
              x86reg::RCX,
              false,
              uint8_t(x86reg::generalReg(Cursor)),
              Target,
              Context,
              uint8_t(x86reg::generalReg(Record))};
  }
  return Reject;
}

// GCC may spill the function and context of a visitor independently.
// Cross-check the call-site expressions against their concrete locations
// and the two-pointer method. Entry locations and order are checked by
// visitIntegerParameters; the LowIR binder checks the actual reloads.
static bool i386SpilledVisitor(
    va_t Entry, llvm::DWARFDie Die,
    std::map<va_t, DWARFDebugContext::I386RegisterForward> &Calls) {
  using namespace llvm::dwarf;
  const auto Origin = inheritedCPrototype(Die);
  if (!Origin || Die.find(DW_AT_type))
    return false;
  const auto Params = listedParameters(Origin);
  const auto Actual = listedParameters(Die);
  if (Params.size() != 3 || Actual.size() != 3 ||
      llvm::any_of(Actual,
                   [](auto P) { return P.find(DW_AT_type).has_value(); }) ||
      !baseEncoding(unqualifiedType(directType(Origin)), 1, DW_ATE_boolean))
    return false;
  if (!i386VisitorPointer(Params[0]) ||
      !i386VisitorCursorType(Params[1], Params[2]))
    return false;

  llvm::DWARFDie Call;
  for (auto Child : Die.children()) {
    if (Child.getTag() != DW_TAG_call_site || Child.find(DW_AT_call_origin))
      continue;
    if (Call || Child.find(DW_AT_call_tail_call) ||
        Child.find(DW_AT_call_target_clobbered))
      return false;
    Call = Child;
  }
  if (!Call)
    return false;
  const auto PC = toAddress(Call.find(DW_AT_call_return_pc));
  uint64_t Begin, End, Section;
  if (!PC || !Die.getLowAndHighPC(Begin, End, Section) || Begin != Entry ||
      *PC <= Entry || *PC >= End ||
      !entryLocationIs(Die, DW_AT_frame_base, *PC, {DW_OP_call_frame_cfa}))
    return false;
  // Only a negative, one-byte SLEB below the saved BP and return PC.
  const auto Spill = [&](llvm::ArrayRef<uint8_t> E, llvm::DWARFDie P) {
    if (E.size() != 3 || E[0] != DW_OP_fbreg || E[2] != DW_OP_deref ||
        (E[1] & 0x80))
      return 0;
    const int CFA = llvm::decodeSLEB128(E.data() + 1);
    if (CFA >= -8 || CFA % 4 ||
        !entryLocationIs(P, DW_AT_location, *PC, E.take_front(2)))
      return 0;
    return CFA;
  };
  const int Target = Spill(i386CallExpr(Call, DW_AT_call_target), Actual[1]);
  int Data = 0;
  unsigned Cursor = 0;
  for (auto P : Call.children()) {
    if (P.getTag() != DW_TAG_call_site_parameter)
      return false;
    const auto Loc = i386CallExpr(P, DW_AT_location);
    const auto V = i386CallExpr(P, DW_AT_call_value);
    if (Loc.size() != 1)
      return false;
    if (Loc.front() == DW_OP_reg0 && !Cursor && V.size() == 2 && !V[1] &&
        (V[0] == DW_OP_breg3 || V[0] == DW_OP_breg6 || V[0] == DW_OP_breg7))
      Cursor = V[0] - DW_OP_breg0;
    else if (Loc.front() == DW_OP_reg2 && !Data) {
      Data = Spill(V, Actual[2]);
      if (!Data)
        return false;
    } else
      return false;
  }
  if (!Cursor || !Target || !Data || Data == Target)
    return false;
  auto [It, Unique] = Calls.try_emplace(
      *PC, DWARFDebugContext::I386RegisterForward{
               Entry, x86reg::RCX, false, uint8_t(x86reg::generalReg(Cursor)),
               int8_t(Target), int8_t(Data)});
  if (!Unique)
    It->second.TargetRegister = InvalidVA;
  return Unique;
}

// Recover member(receiver, index, out, ...) only when the table
// path, formal receiver, call-site values and local output objects agree.
// A list of pushes alone describes the stack suffix, not this signature.
struct I386OutputMethods {
  llvm::DWARFDie Formal, Receiver, Table;
  uint32_t TableOffset = 0;
  int32_t Home = 0;
  va_t SavedAt = InvalidVA;
  llvm::SmallDenseMap<llvm::ArrayRef<uint8_t>, llvm::DWARFDie, 8> Locals;

  static llvm::SmallVector<uint8_t, 8> location(int32_t Offset) {
    llvm::SmallVector<uint8_t, 8> Expr{llvm::dwarf::DW_OP_fbreg};
    uint8_t Bytes[10];
    const unsigned N = llvm::encodeSLEB128(Offset, Bytes);
    Expr.append(Bytes, Bytes + N);
    return Expr;
  }

  bool proveHome(va_t Entry, va_t PC, int32_t CFA) {
    using namespace llvm::dwarf;
    auto Locations = Formal.getLocations(DW_AT_location);
    if (!Locations) {
      llvm::consumeError(Locations.takeError());
      return false;
    }
    const auto Expr = location(CFA);
    // Repeated ranges for the same spill are common; a second home
    // makes a frame-relative reload ambiguous.
    for (const auto &L : *Locations) {
      if (L.Expr.empty() || L.Expr.front() != DW_OP_fbreg)
        continue;
      if (!L.Range || L.Range->LowPC <= Entry ||
          L.Range->LowPC >= L.Range->HighPC || !llvm::equal(Expr, L.Expr))
        return false;
      SavedAt = std::min(SavedAt, L.Range->LowPC);
    }
    return SavedAt < PC &&
           entryLocationIs(Formal, DW_AT_location, SavedAt, Expr);
  }

  bool prepare(llvm::DWARFDie Die, va_t Entry, va_t PC, int32_t CFA,
               uint8_t ReceiverExpr) {
    using namespace llvm::dwarf;
    if (!Formal)
      Formal = listedParameters(Die).front();
    if (!CFA &&
        !entryLocationIs(Formal, DW_AT_location, PC,
                         {uint8_t(ReceiverExpr - DW_OP_breg0 + DW_OP_reg0)}))
      return false;
    if (Receiver)
      return Home == CFA && (!CFA || SavedAt < PC);
    const auto Source =
        Formal.find(DW_AT_abstract_origin)
            ? Formal.getAttributeValueAsReferencedDie(DW_AT_abstract_origin)
            : Formal;
    if (!i386VisitorPointer(Source) || (CFA && !proveHome(Entry, PC, CFA)))
      return false;
    Home = CFA;
    Receiver = Source;
    for (const auto D : Die.children()) {
      if (D.getTag() != DW_TAG_variable)
        continue;
      const auto At = i386CallExpr(D, DW_AT_location);
      if (At.empty() || At.front() != DW_OP_fbreg)
        continue;
      const auto V =
          D.find(DW_AT_abstract_origin)
              ? D.getAttributeValueAsReferencedDie(DW_AT_abstract_origin)
              : D;
      auto [It, Unique] =
          Locals.try_emplace(At, unqualifiedType(directType(V)));
      if (!Unique)
        It->second = {};
    }
    return true;
  }

  uint8_t outputs(llvm::DWARFDie Die, va_t Entry, va_t PC, uint64_t Target,
                  const std::array<llvm::ArrayRef<uint8_t>, 3> &Args,
                  DWARFDebugContext::I386OutputLookup Lookup, bool &Status) {
    using namespace llvm::dwarf;
    // EAX holds the receiver and ECX the first output. EDX may not
    // have a debug expression, but must always have a proved definition.
    if (Args[0].empty() || Args[1].empty() || Args[1][0] != DW_OP_fbreg)
      return 0;
    const auto Site = Lookup(Entry, PC, Target);
    if (!Site ||
        !entryLocationIs(Die, DW_AT_frame_base, PC, {DW_OP_call_frame_cfa}))
      return 0;
    const auto Loaded = [](llvm::ArrayRef<uint8_t> E, int32_t CFA) {
      auto Expr = location(CFA);
      Expr.push_back(DW_OP_deref);
      return llvm::equal(E, Expr);
    };
    const auto Saved = [](llvm::ArrayRef<uint8_t> E, uint64_t Reg,
                          int32_t Offset) {
      if (E.empty() ||
          (E[0] != DW_OP_breg3 && E[0] != DW_OP_breg6 && E[0] != DW_OP_breg7) ||
          x86reg::generalReg(E[0] - DW_OP_breg0) != Reg)
        return false;
      uint8_t Bytes[10];
      const auto N = llvm::encodeSLEB128(Offset, Bytes);
      return llvm::equal(E.drop_front(), llvm::ArrayRef(Bytes, N));
    };
    if (Site->SavedRegister) {
      if (!Saved(Args[0], Site->SavedRegister, 0))
        return 0;
    } else if (!Loaded(Args[0], Site->HomeCFA))
      return 0;
    if (Site->Reload) {
      if (!Loaded(Args[1], Site->Reload->OutputCFA) ||
          !Loaded(Args[2], Site->Reload->IndexCFA))
        return 0;
    } else if (!llvm::equal(Args[1], location(Site->FirstCFA)) ||
               (!Args[2].empty() &&
                !Saved(Args[2], Site->IndexRegister, Site->Bias)))
      return 0;
    if (!prepare(Die, Entry, PC, Site->HomeCFA, Args[0][0]))
      return 0;
    if (!TableOffset) {
      TableOffset = Site->Table;
      Table = i386Member(Receiver, TableOffset, /*AllowDisjointBits=*/true);
    }
    if (!Table || TableOffset != Site->Table)
      return 0;
    const auto Field = i386Member(Table, Site->Member);
    const auto Method = unqualifiedType(directType(i386VisitorPointer(Field)));
    if (!Method || Method.getTag() != DW_TAG_subroutine_type ||
        !hasOrderedCPrototype(Method))
      return 0;
    if (Site->Reload ? !baseEncoding(unqualifiedType(directType(Method)), 4,
                                     DW_ATE_signed)
                     : Method.find(DW_AT_type).has_value())
      return 0;
    const auto Params = listedParameters(Method);
    if (Params.size() != 2u + Site->Count ||
        i386VisitorPointer(Params[0]) != i386VisitorPointer(Receiver) ||
        Params[1].getTag() != DW_TAG_formal_parameter ||
        Params[1].find(DW_AT_artificial) ||
        !baseEncoding(unqualifiedType(directType(Params[1])), 4, DW_ATE_signed))
      return 0;
    for (unsigned I = 0; I < Site->Count; ++I) {
      const auto Byte =
          unqualifiedType(directType(i386VisitorPointer(Params[I + 2])));
      if (!baseEncoding(Byte, 1, DW_ATE_unsigned_char))
        return 0;
      if (Locals.lookup(location(Site->FirstCFA + int32_t(I))) != Byte)
        return 0;
    }
    Status = Site->Reload.has_value();
    return Site->Count;
  }
};

// The existing full-bank proof requires all three entry values.
static std::optional<uint64_t>
i386ForwardTarget(llvm::DWARFDie Die, llvm::DWARFDie Scope, llvm::DWARFDie Call,
                  va_t Entry, va_t PC,
                  DWARFDebugContext::I386MethodLookup Lookup,
                  DWARFDebugContext::I386OutputLookup OutputLookup,
                  I386OutputMethods &Methods, uint8_t &Outputs, bool &Status) {
  using namespace llvm::dwarf;
  if (Call.find(DW_AT_call_origin) || Call.find(DW_AT_call_tail_call) ||
      Call.find(DW_AT_call_target_clobbered))
    return std::nullopt;
  const auto Target = i386CallExpr(Call, DW_AT_call_target);
  if (Target.size() != 2 || Target[1] != 0 ||
      (Target[0] != DW_OP_breg3 && Target[0] != DW_OP_breg6 &&
       Target[0] != DW_OP_breg7))
    return std::nullopt;
  const auto Reg = x86reg::generalReg(Target[0] - DW_OP_breg0);
  if (Lookup) {
    if (!i386PairMethod(Die, Scope, Call, Entry, PC, Reg, Lookup))
      return std::nullopt;
    return Reg;
  }
  std::array<llvm::ArrayRef<uint8_t>, 3> Args;
  unsigned Seen = 0;
  for (auto Param : Call.children()) {
    if (Param.getTag() != DW_TAG_call_site_parameter)
      return std::nullopt;
    const auto Where = i386CallExpr(Param, DW_AT_location);
    if (Where.size() != 1 || Where[0] < DW_OP_reg0 || Where[0] > DW_OP_reg2)
      return std::nullopt;
    const unsigned Index = Where[0] - DW_OP_reg0;
    if (!Args[Index].empty())
      return std::nullopt;
    Args[Index] = i386CallExpr(Param, DW_AT_call_value);
    if (Args[Index].empty())
      return std::nullopt;
    const uint8_t Value[] = {DW_OP_entry_value, 1, Where[0]};
    if (llvm::equal(Args[Index], Value))
      Seen |= 1u << Index;
  }
  if (Seen != 7 && OutputLookup && Scope == Die)
    Outputs = Methods.outputs(Die, Entry, PC, Reg, Args, OutputLookup, Status);
  if (Seen != 7 && !Outputs)
    return std::nullopt;
  return Reg;
}
} // namespace

// A discarded pointer may be a literal null, or recoverable only after
// entry from the call site's abstract parameter. Neither takes a slot.
static bool debugOnlyI386Parameter(llvm::DWARFDie Param, llvm::DWARFDie Removed,
                                   va_t Entry, va_t End) {
  using namespace llvm::dwarf;
  if (const auto Value = Param.find(DW_AT_const_value))
    return Value->getAsUnsignedConstant() == 0 && !Param.find(DW_AT_location);
  auto Locations = Param.getLocations(DW_AT_location);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    return false;
  }
  if (Locations->empty())
    return false;
  // DW_OP_GNU_parameter_ref takes a CU-relative DIE offset.
  constexpr uint8_t ParameterRef = 0xfa;
  const auto Offset = Removed.getOffset() - Param.getDwarfUnit()->getOffset();
  for (const auto &L : *Locations)
    if (!L.Range || L.Range->LowPC <= Entry ||
        L.Range->LowPC >= L.Range->HighPC || L.Range->HighPC > End ||
        L.Expr.size() != 6 || L.Expr.front() != ParameterRef ||
        llvm::support::endian::read32le(L.Expr.data() + 1) != Offset ||
        L.Expr.back() != DW_OP_stack_value)
      return false;
  return true;
}

// GCC can move a discarded formal behind all live ones. Require the
// original order and actual entry location of each remaining scalar.
bool DWARFDebugContext::Impl::visitI386CloneParameters(
    va_t Entry, llvm::DWARFDie Die,
    llvm::function_ref<bool(llvm::DWARFDie, uint16_t, bool)> Visit) {
  using namespace llvm::dwarf;
  const auto Origin = inheritedCPrototype(Die);
  uint64_t Begin, End, Section;
  if (!Origin || Die.find(DW_AT_type) ||
      Die.getDwarfUnit()->getFormat() != DWARF32 ||
      !Die.getLowAndHighPC(Begin, End, Section) || Begin != Entry)
    return false;

  const auto Params = listedParameters(Die);
  if (Params.empty() || Params.size() > limits::ir::kMaxSourceABIParameters)
    return false;
  for (auto P : Params)
    if (P.getTag() != DW_TAG_formal_parameter || P.find(DW_AT_type) ||
        P.find(DW_AT_artificial) || P.find(DW_AT_specification) ||
        (P != Params.back() && P.find(DW_AT_const_value)))
      return false;
  const auto Removed =
      Params.back().getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
  if (!Removed || Removed.getDwarfUnit() != Die.getDwarfUnit() ||
      !completeValueAttributes(Params.back()) ||
      !debugOnlyI386Parameter(Params.back(), Removed, Entry, End))
    return false;

  size_t Live = 0;
  bool Skipped = false;
  const auto Match = [&](llvm::DWARFDie Formal, uint16_t Bytes, bool Pointer) {
    if (Bytes > 8 || Formal.find(DW_AT_specification) ||
        Formal.find(DW_AT_abstract_origin) || Live + 1 >= Params.size())
      return false;
    if (Formal == Removed) {
      Skipped = true;
      return Pointer;
    }
    const auto Actual = Params[Live++];
    return Actual.getAttributeValueAsReferencedDie(DW_AT_abstract_origin) ==
               Formal &&
           Visit(Actual, Bytes, Pointer);
  };
  return visitIntegerParameters(Origin, 4, ParameterForm::I386Regparm, Match) &&
         Skipped && Live + 1 == Params.size();
}

std::map<va_t, std::vector<uint16_t>>
DWARFDebugContext::embeddedI386RegparmParameters(
    const BinaryImage &Image, std::span<const va_t> Entries,
    std::map<va_t, I386RegisterForward> *Forwards, I386MethodLookup Lookup,
    I386OutputLookup OutputLookup) {
  using namespace llvm::dwarf;
  if (Image.Arch != Arch::X86)
    return {};
  // A C prototype alone cannot distinguish regparm, asmlinkage or a
  // local specialization. Require entry locations or a separately
  // proved stack dispatch; a later spill is not an incoming argument.
  constexpr uint8_t Regs[] = {DW_OP_reg0, DW_OP_reg2, DW_OP_reg1};
  std::map<va_t, I386RegisterForward> Calls;
  std::map<va_t, std::vector<uint16_t>> Candidates;
  llvm::DWARFDie ConstantCopy;
  const auto Found = embeddedCDefinitions(
      Image, Entries,
      [&](va_t Entry, llvm::DWARFDie Die) {
        std::vector<uint16_t> Widths;
        unsigned Register = 0;
        uint64_t StackBytes = 0;
        bool AllPointers = true;
        const auto Visit = [&](llvm::DWARFDie Param, uint16_t Bytes,
                               bool Pointer) {
          AllPointers &= Pointer;
          const unsigned Words = llvm::divideCeil(Bytes, 4u);
          if (!StackBytes && Bytes <= 8 &&
              Register + Words <= std::size(Regs)) {
            // A doubleword needs both low and high pieces in ABI order.
            // Neither a bare register nor a later spill identifies the pair.
            if (Words == 2) {
              if (!entryLocationIs(Param, DW_AT_location, Entry,
                                   {Regs[Register], DW_OP_piece, 4,
                                    Regs[Register + 1], DW_OP_piece, 4}))
                return false;
            } else if (!entryLocationIs(Param, DW_AT_location, Entry,
                                        {Regs[Register]}))
              return false;
            Register += Words;
          } else {
            if (!StackBytes && !entryLocationIs(Die, DW_AT_frame_base, Entry,
                                                {DW_OP_call_frame_cfa}))
              return false;
            // Once the first stack operand is reached the rest must
            // follow it at the CFA, even if registers are still free.
            uint8_t Expr[1 + 10] = {DW_OP_fbreg};
            const auto N = llvm::encodeSLEB128(StackBytes, Expr + 1);
            if (!entryLocationIs(Param, DW_AT_location, Entry, {Expr, N + 1}) &&
                !(Bytes > 8 && !StackBytes && Register == 1 &&
                  Widths.size() == 1 && Widths.front() == 4 &&
                  i386DispatchedRecord(Die, Param, Entry, Bytes)))
              return false;
            StackBytes += Words * 4;
          }
          Widths.push_back(Bytes);
          return true;
        };
        if (Die == ConstantCopy) {
          // Visit proves the register prefix and the entire stack suffix.
          // An eight-byte scalar can leave ECX unused.
          if (!Impl::visitI386CloneParameters(Entry, Die, Visit) || !StackBytes)
            return false;
        } else if (!Impl::visitIntegerParameters(
                       Die, 4, Impl::ParameterForm::I386Regparm, Visit) ||
                   Widths.empty())
          return false;
        const bool Pair = Lookup && Widths.size() == 2 && Widths[0] == 4 &&
                          Widths[1] == 8 && Die.find(DW_AT_abstract_origin);
        const bool Predicate =
            Forwards && AllPointers && !StackBytes && Register >= 2 &&
            !Die.find(DW_AT_abstract_origin) &&
            baseEncoding(unqualifiedType(directType(Die)), 1, DW_ATE_boolean);
        if (Predicate ||
            (Forwards && Register == std::size(Regs) &&
             (Pair || (StackBytes && llvm::all_of(Widths, [](uint16_t W) {
                         return W == 4;
                       }))))) {
          I386OutputMethods Methods;
          // An inlined wrapper can contain another dispatch. Keep only
          // call sites in this concrete definition, never out-of-line DIEs.
          llvm::SmallVector<llvm::DWARFDie, 4> Scopes{Die};
          while (!Scopes.empty()) {
            const auto Scope = Scopes.pop_back_val();
            for (auto Site : Scope.children()) {
              if (Site.getTag() == DW_TAG_inlined_subroutine ||
                  Site.getTag() == DW_TAG_lexical_block) {
                Scopes.push_back(Site);
                continue;
              }
              if (Site.getTag() != DW_TAG_call_site)
                continue;
              if (const auto PC = toAddress(Site.find(DW_AT_call_return_pc))) {
                uint8_t Outputs = 0;
                bool Status = false;
                auto Forward =
                    Predicate
                        ? i386RecordVisitor(Die, Scope, Site, Entry, *PC)
                        : I386RegisterForward{
                              Entry,
                              i386ForwardTarget(
                                  Die, Scope, Site, Entry, *PC,
                                  Pair ? Lookup : I386MethodLookup(nullptr),
                                  OutputLookup, Methods, Outputs, Status)
                                  .value_or(InvalidVA),
                              Pair};
                Forward.Outputs = Outputs;
                Forward.ReturnsStatus = Status;
                auto [It, Unique] = Calls.try_emplace(*PC, Forward);
                if (!Unique)
                  It->second.TargetRegister = InvalidVA;
              }
            }
          }
        }
        Candidates.emplace(Entry, std::move(Widths));
        return true;
      },
      [&](va_t Entry, llvm::DWARFDie Die, llvm::StringRef Name,
          llvm::StringRef Symbol) {
        if (constantPropagationParent(Symbol) == Name) {
          ConstantCopy = Die;
          return true;
        }
        // GCC can drop an unused result while retaining all three inputs.
        // The exact suffix only identifies a candidate; do not inherit the
        // result.
        return Forwards && Symbol.consume_front(Name) &&
               Symbol.consume_front(".isra.") && !Symbol.empty() &&
               llvm::all_of(Symbol, llvm::isDigit) &&
               i386SpilledVisitor(Entry, Die, Calls);
      });
  std::map<va_t, std::vector<uint16_t>> Accepted;
  for (va_t Entry : Found)
    Accepted.insert(Candidates.extract(Entry));
  if (Forwards) {
    std::erase_if(Calls, [&](const auto &Item) {
      return Item.second.TargetRegister == InvalidVA ||
             !Accepted.contains(Item.second.Caller);
    });
    *Forwards = std::move(Calls);
  }
  return Accepted;
}

std::map<va_t, std::vector<bool>>
DWARFDebugContext::embeddedWordPointerParameters(
    const BinaryImage &Image, std::span<const va_t> Entries) {
  const auto Word = Image.getPointerSize();
  std::map<va_t, std::vector<bool>> Candidates;
  const auto Found =
      embeddedCDefinitions(Image, Entries, [&](va_t Entry, llvm::DWARFDie Die) {
        std::vector<bool> Pointers;
        if (!Impl::visitIntegerParameters(
                Die, Word, Impl::ParameterForm::OneWord,
                [&](llvm::DWARFDie, uint16_t, bool Pointer) {
                  Pointers.push_back(Pointer);
                  return true;
                }))
          return false;
        if (!llvm::is_contained(Pointers, true))
          return false;
        Candidates.emplace(Entry, std::move(Pointers));
        return true;
      });
  // The extent registry checks overlapping definitions after visiting
  // all matching units. Never publish a provisional or partial result.
  std::map<va_t, std::vector<bool>> Accepted;
  for (va_t Entry : Found)
    Accepted.insert(Candidates.extract(Entry));
  return Accepted;
}

AuthenticatedReturnValueState
DWARFDebugContext::Impl::classifyReturnValue(llvm::DWARFDie Die, int Depth) {
  using Kind = AuthenticatedReturnKind;
  if (!Die.isValid() ||
      Depth >
          ::neverd::limits::debug::
              kDWARFLoaderDWARFDebugContextImplClassifyReturnValueDepthLimit)
    return {};

  const auto byteSize = [&](bool PointerDefault) -> std::optional<uint16_t> {
    const StrictAttributeLookup Attr =
        strictAttribute(Die, llvm::dwarf::DW_AT_byte_size);
    if (Attr.TheStatus == StrictAttributeLookup::Status::Malformed)
      return std::nullopt;
    if (Attr.TheStatus == StrictAttributeLookup::Status::Absent) {
      if (!PointerDefault || !Die.getDwarfUnit())
        return std::nullopt;
      const uint8_t AddressSize = Die.getDwarfUnit()->getAddressByteSize();
      return AddressSize == 0 ? std::nullopt
                              : std::optional<uint16_t>(AddressSize);
    }
    const std::optional<uint64_t> Size = Attr.Value.getAsUnsignedConstant();
    if (!Size || *Size == 0 || *Size > std::numeric_limits<uint16_t>::max())
      return std::nullopt;
    return static_cast<uint16_t>(*Size);
  };

  switch (Die.getTag()) {
  case llvm::dwarf::DW_TAG_base_type: {
    const StrictAttributeLookup Encoding =
        strictAttribute(Die, llvm::dwarf::DW_AT_encoding);
    if (Encoding.TheStatus != StrictAttributeLookup::Status::Found)
      return {};
    const std::optional<uint64_t> Enc = Encoding.Value.getAsUnsignedConstant();
    if (!Enc)
      return {};
    const std::optional<uint16_t> Size = byteSize(false);
    if (!Size)
      return {};
    if (*Enc == llvm::dwarf::DW_ATE_float)
      return {Kind::FloatingPoint, *Size};
    switch (*Enc) {
    case llvm::dwarf::DW_ATE_address:
    case llvm::dwarf::DW_ATE_boolean:
    case llvm::dwarf::DW_ATE_signed:
    case llvm::dwarf::DW_ATE_signed_char:
    case llvm::dwarf::DW_ATE_unsigned:
    case llvm::dwarf::DW_ATE_unsigned_char:
      return {Kind::Integer, *Size};
    default:
      return {};
    }
  }
  case llvm::dwarf::DW_TAG_pointer_type: {
    const std::optional<uint16_t> Size = byteSize(true);
    return Size ? AuthenticatedReturnValueState{Kind::Pointer, *Size}
                : AuthenticatedReturnValueState{};
  }
  case llvm::dwarf::DW_TAG_typedef:
  case llvm::dwarf::DW_TAG_const_type:
  case llvm::dwarf::DW_TAG_volatile_type:
  case llvm::dwarf::DW_TAG_restrict_type: {
    const StrictAttributeLookup Type =
        strictAttribute(Die, llvm::dwarf::DW_AT_type);
    if (Type.TheStatus != StrictAttributeLookup::Status::Found)
      return {};
    const llvm::DWARFDie Referenced =
        Die.getAttributeValueAsReferencedDie(Type.Value);
    return Referenced.isValid() ? classifyReturnValue(Referenced, Depth + 1)
                                : AuthenticatedReturnValueState{};
  }
  case llvm::dwarf::DW_TAG_array_type:
  case llvm::dwarf::DW_TAG_structure_type:
  case llvm::dwarf::DW_TAG_class_type:
  case llvm::dwarf::DW_TAG_union_type: {
    const std::optional<uint16_t> Size = byteSize(false);
    return Size ? AuthenticatedReturnValueState{Kind::Aggregate, *Size}
                : AuthenticatedReturnValueState{};
  }
  case llvm::dwarf::DW_TAG_enumeration_type: {
    const std::optional<uint16_t> Size = byteSize(false);
    return Size ? AuthenticatedReturnValueState{Kind::Integer, *Size}
                : AuthenticatedReturnValueState{};
  }
  default:
    // References, unspecified types, subroutines, and extensions require ABI
    // handling that this reader does not yet validate.  Keep them Unknown.
    return {};
  }
}

std::optional<std::pair<TypeRef, AuthenticatedReturnValueState>>
DWARFDebugContext::Impl::goReturnValue(llvm::DWARFDie Die, va_t Entry,
                                       RecordSignatureTypes &Records) const {
  // Go gives a function no DW_AT_type: each result is a formal parameter
  // (goResult).  A unit built with the stack ABI returns them on the stack,
  // as no value C returns.
  if (!ofGoUnit(Die) || !goRegisterABIUnit(Die))
    return std::nullopt;
  const std::pair<TypeRef, AuthenticatedReturnValueState> Unstated;
  // An out-of-line copy of an inlined function lists what it keeps; the
  // abstract function it refers to lists the whole signature.
  llvm::DWARFDie Declared = Die;
  if (const llvm::DWARFDie Origin = Die.getAttributeValueAsReferencedDie(
          llvm::dwarf::DW_AT_abstract_origin))
    Declared = Origin;
  std::vector<llvm::DWARFDie> Results;
  for (const llvm::DWARFDie Child : Declared.children())
    if (Child.getTag() == llvm::dwarf::DW_TAG_formal_parameter &&
        goResult(Child))
      Results.push_back(Child);
  const std::string File =
      Die.getDeclFile(llvm::DILineInfoSpecifier::FileLineInfoKind::RawValue);
  if (llvm::StringRef(File).ends_with("<autogenerated>")) {
    // A function the compiler generates takes its inputs in registers, but
    // an ABI0 wrapper of one, which assembly calls, takes them on the stack
    // and returns its results there.
    const bool Registers =
        llvm::any_of(Die.children(), [&](const llvm::DWARFDie &Child) {
          return Child.getTag() == llvm::dwarf::DW_TAG_formal_parameter &&
                 !goResult(Child) && goEntersInRegister(Child, Entry);
        });
    if (!Registers && !Results.empty())
      return Unstated;
  } else if (!llvm::StringRef(File).ends_with(".go")) {
    // An assembly routine's DWARF lists none of its parameters or results,
    // and the one of a routine with no declaring file none either.
    return Unstated;
  }
  if (Results.empty())
    return std::pair{
        NdType::makeVoid(),
        AuthenticatedReturnValueState{AuthenticatedReturnKind::NoValue, 0}};
  // Go returns a value of several words, or several values, a word to a
  // register, where C returns at most one.
  if (Results.size() != 1)
    return Unstated;
  const llvm::DWARFDie Type = declaredTypeDie(Results.front());
  const AuthenticatedReturnValueState State = classifyReturnValue(Type);
  const uint8_t Word = Die.getDwarfUnit()->getAddressByteSize();
  using Kind = AuthenticatedReturnKind;
  if (!((State.Kind == Kind::Integer && State.Size <= Word) ||
        (State.Kind == Kind::Pointer && State.Size == Word) ||
        (State.Kind == Kind::FloatingPoint &&
         (State.Size == 4 || State.Size == 8))))
    return Unstated;
  TypeRef Return = signatureType(Type, Records);
  if (!Return || Return->Kind == NdTypeKind::Unknown)
    return Unstated;
  return std::pair{std::move(Return), State};
}

std::optional<GoMixedResultLayout>
DWARFDebugContext::Impl::goMixedResultLayout(llvm::DWARFDie Die) const {
  if (!Die.isValid() || !ofGoUnit(Die) || !goRegisterABIUnit(Die) ||
      Die.getDwarfUnit()->getAddressByteSize() != 8 ||
      !llvm::StringRef(
           Die.getDeclFile(
               llvm::DILineInfoSpecifier::FileLineInfoKind::RawValue))
           .ends_with(".go"))
    return std::nullopt;

  // An out-of-line copy may describe only the values it keeps; the
  // abstract subprogram describes all the parameters in declaration order.
  if (Die.find(llvm::dwarf::DW_AT_abstract_origin))
    Die = Die.getAttributeValueAsReferencedDie(
        llvm::dwarf::DW_AT_abstract_origin);
  if (!Die.isValid() || Die.find(llvm::dwarf::DW_AT_specification))
    return std::nullopt;
  const size_t BankSize = goIntegerArgumentRegisters(Arch::X64).size();
  const unsigned Word = Die.getDwarfUnit()->getAddressByteSize();
  GoMixedResultLayout Layout;
  bool AtResults = false;
  for (llvm::DWARFDie Parameter : Die.children()) {
    if (Parameter.getTag() == llvm::dwarf::DW_TAG_unspecified_parameters)
      return std::nullopt;
    if (Parameter.getTag() != llvm::dwarf::DW_TAG_formal_parameter)
      continue;
    const auto Out = llvm::dwarf::toUnsigned(
        Parameter.findRecursively(llvm::dwarf::DW_AT_variable_parameter));
    if (!Out || *Out > 1 || (!*Out && AtResults))
      return std::nullopt;
    AtResults |= *Out != 0;
    const llvm::DWARFDie Type = unqualifiedType(declaredTypeDie(Parameter));
    if (!Type.isValid())
      return std::nullopt;
    const auto Scalar = classifyReturnValue(Type);
    if (Scalar.Kind == AuthenticatedReturnKind::Integer ||
        Scalar.Kind == AuthenticatedReturnKind::Pointer) {
      if (!llvm::isPowerOf2_64(Scalar.Size) || Scalar.Size > Word ||
          (Scalar.Kind == AuthenticatedReturnKind::Pointer &&
           Scalar.Size != Word))
        return std::nullopt;
      auto &Bank = AtResults ? Layout.RegisterResults : Layout.RegisterInputs;
      if (Bank.size() == BankSize)
        return std::nullopt;
      Bank.push_back(Scalar.Size);
      if (!AtResults)
        Layout.PointerInputs.push_back(Scalar.Kind ==
                                       AuthenticatedReturnKind::Pointer);
      continue;
    }
    if (!AtResults || Layout.StackResultBytes ||
        (Type.getTag() != llvm::dwarf::DW_TAG_structure_type &&
         Type.getTag() != llvm::dwarf::DW_TAG_array_type))
      return std::nullopt;
    ValueLayout Fields;
    const auto Shape = layOut(Type, 0, 0, Fields);
    if (!Shape || !Shape->Align || Shape->Align > Word ||
        Shape->Bytes <= BankSize * Word || Shape->Bytes % Word ||
        Shape->Bytes > UINT32_MAX || !Fields.LeavesKnown ||
        Fields.Leaves.size() <= BankSize)
      return std::nullopt;
    // More integer scalars than the whole result bank force the aggregate
    // onto the stack. A large floating point record can fit its own bank.
    uint64_t End = 0;
    for (const NdScalarLeaf &Field : Fields.Leaves) {
      if (Field.Floating || !llvm::isPowerOf2_64(Field.Size) ||
          Field.Size > Word || Field.Offset < End)
        return std::nullopt;
      End = uint64_t(Field.Offset) + Field.Size;
    }
    Layout.StackResultBytes = static_cast<uint32_t>(Shape->Bytes);
  }
  if (!Layout.StackResultBytes)
    return std::nullopt;
  uint64_t FrameBytes = Layout.StackResultBytes;
  for (const uint16_t Width : Layout.RegisterInputs)
    FrameBytes = llvm::alignTo(FrameBytes, Width) + Width;
  FrameBytes = llvm::alignTo(FrameBytes, Word);
  if (FrameBytes > UINT32_MAX)
    return std::nullopt;
  Layout.ArgumentFrameBytes = static_cast<uint32_t>(FrameBytes);
  return Layout;
}

namespace {

/// Gives a value of the DWARF type \p Type registers as Go's internal ABI
/// does (abi-internal.md), after those \p Out holds: an integer or pointer
/// takes an integer register, a float a floating one, a complex two, a struct
/// its fields in order and an array of at most one element its element.
/// False for any other value, which the ABI passes in memory, and for a type
/// this reader does not know.
bool goAssignRegisters(llvm::DWARFDie Type, unsigned Word,
                       GoRegisterResults &Out, int Depth) {
  Type = unqualifiedType(Type);
  if (!Type.isValid() ||
      Depth > ::neverd::limits::debug::kDWARFLoaderMaxLayoutDepth)
    return false;
  const std::optional<uint64_t> Size =
      llvm::dwarf::toUnsigned(Type.find(llvm::dwarf::DW_AT_byte_size));
  const auto Referenced = [](llvm::DWARFDie Die) {
    return Die.getAttributeValueAsReferencedDie(llvm::dwarf::DW_AT_type);
  };
  switch (Type.getTag()) {
  case llvm::dwarf::DW_TAG_base_type: {
    const std::optional<uint64_t> Encoding =
        llvm::dwarf::toUnsigned(Type.find(llvm::dwarf::DW_AT_encoding));
    if (!Size || !Encoding)
      return false;
    switch (*Encoding) {
    case llvm::dwarf::DW_ATE_float:
      if (*Size != 4 && *Size != 8)
        return false;
      Out.Floating.push_back(static_cast<uint16_t>(*Size));
      return true;
    case llvm::dwarf::DW_ATE_complex_float:
      if (*Size != 8 && *Size != 16)
        return false;
      Out.Floating.push_back(static_cast<uint16_t>(*Size / 2));
      Out.Floating.push_back(static_cast<uint16_t>(*Size / 2));
      return true;
    case llvm::dwarf::DW_ATE_boolean:
    case llvm::dwarf::DW_ATE_signed:
    case llvm::dwarf::DW_ATE_signed_char:
    case llvm::dwarf::DW_ATE_unsigned:
    case llvm::dwarf::DW_ATE_unsigned_char:
      if (!*Size || !llvm::isPowerOf2_64(*Size) || *Size > Word)
        return false;
      Out.Integer.push_back(static_cast<uint16_t>(*Size));
      return true;
    default:
      return false;
    }
  }
  case llvm::dwarf::DW_TAG_pointer_type:
    if (Size && *Size != Word)
      return false;
    Out.Integer.push_back(static_cast<uint16_t>(Word));
    return true;
  case llvm::dwarf::DW_TAG_structure_type: {
    // A string, slice or interface is a record of its words too. A record
    // with bytes and no member its DWARF lists holds what no register says.
    bool Members = false;
    for (const llvm::DWARFDie Member : Type.children()) {
      if (Member.getTag() != llvm::dwarf::DW_TAG_member)
        continue;
      Members = true;
      if (!goAssignRegisters(Referenced(Member), Word, Out, Depth + 1))
        return false;
    }
    return Members || (Size && *Size == 0);
  }
  case llvm::dwarf::DW_TAG_array_type: {
    std::optional<uint64_t> Count;
    for (const llvm::DWARFDie Range : Type.children()) {
      if (Range.getTag() != llvm::dwarf::DW_TAG_subrange_type)
        continue;
      if (Count)
        return false;
      if (const auto Stated =
              llvm::dwarf::toUnsigned(Range.find(llvm::dwarf::DW_AT_count)))
        Count = *Stated;
      else if (const auto Upper = llvm::dwarf::toUnsigned(
                   Range.find(llvm::dwarf::DW_AT_upper_bound)))
        Count = *Upper + 1;
      else
        return false;
    }
    if (!Count || *Count > 1)
      return false;
    return *Count == 0 ||
           goAssignRegisters(Referenced(Type), Word, Out, Depth + 1);
  }
  default:
    return false;
  }
}

} // namespace

std::optional<GoRegisterResults>
DWARFDebugContext::Impl::goRegisterResults(llvm::DWARFDie Die) const {
  if (!Die.isValid() || !ofGoUnit(Die) || !goRegisterABIUnit(Die) ||
      Die.getDwarfUnit()->getAddressByteSize() != 8 ||
      !llvm::StringRef(
           Die.getDeclFile(
               llvm::DILineInfoSpecifier::FileLineInfoKind::RawValue))
           .ends_with(".go"))
    return std::nullopt;
  // The abstract subprogram lists every result, as goMixedResultLayout reads.
  if (Die.find(llvm::dwarf::DW_AT_abstract_origin))
    Die = Die.getAttributeValueAsReferencedDie(
        llvm::dwarf::DW_AT_abstract_origin);
  if (!Die.isValid() || Die.find(llvm::dwarf::DW_AT_specification))
    return std::nullopt;
  const unsigned Word = Die.getDwarfUnit()->getAddressByteSize();
  GoRegisterResults Results;
  bool AtResults = false;
  // Go lists the results of a function that defers twice, the second time
  // for the copies its deferred calls may change: a result an earlier one
  // names is that result, of the same type.
  std::map<std::string, uint64_t> Named;
  for (llvm::DWARFDie Parameter : Die.children()) {
    if (Parameter.getTag() == llvm::dwarf::DW_TAG_unspecified_parameters)
      return std::nullopt;
    if (Parameter.getTag() != llvm::dwarf::DW_TAG_formal_parameter)
      continue;
    const auto Out = llvm::dwarf::toUnsigned(
        Parameter.findRecursively(llvm::dwarf::DW_AT_variable_parameter));
    if (!Out || *Out > 1 || (!*Out && AtResults))
      return std::nullopt;
    if (!*Out)
      continue;
    AtResults = true;
    const llvm::DWARFDie Type = declaredTypeDie(Parameter);
    if (!Type.isValid())
      return std::nullopt;
    if (const char *Name = Parameter.getShortName(); Name && *Name) {
      const auto [Seen, First] = Named.try_emplace(Name, Type.getOffset());
      if (!First) {
        if (Seen->second != Type.getOffset())
          return std::nullopt;
        continue;
      }
    }
    if (!goAssignRegisters(Type, Word, Results, 0))
      return std::nullopt;
  }
  // Results past a bank go to memory, which is the mixed layout's to say.
  if (Results.Integer.size() > goIntegerArgumentRegisters(Arch::X64).size() ||
      Results.Floating.size() > goFloatArgumentRegisters(Arch::X64).size())
    return std::nullopt;
  return Results;
}

std::vector<DWARFDebugContext::Impl::Location>
DWARFDebugContext::Impl::decodeLocations(llvm::DWARFDie Die,
                                         llvm::dwarf::Attribute Attr,
                                         llvm::DWARFUnit *Unit,
                                         bool IsFrameBase) const {
  std::vector<Location> Result;
  llvm::Expected<llvm::DWARFLocationExpressionsVector> Locations =
      locationsOf(Die, Attr);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    Result.push_back(Location{std::nullopt, StackCoordinate::Malformed, 0});
    return Result;
  }

  for (const llvm::DWARFLocationExpression &Entry : *Locations) {
    Location Decoded;
    if (Entry.Range) {
      if (!Entry.Range->valid() || Entry.Range->LowPC >= Entry.Range->HighPC) {
        Result.push_back(Location{std::nullopt, StackCoordinate::Malformed, 0});
        continue;
      }
      Decoded.Range = AddressRange{Entry.Range->LowPC, Entry.Range->HighPC};
    }

    llvm::StringRef Bytes(reinterpret_cast<const char *>(Entry.Expr.data()),
                          Entry.Expr.size());
    llvm::DataExtractor Extractor(Bytes, Unit->isLittleEndian(),
                                  Unit->getAddressByteSize());
    llvm::DWARFExpression Expression(Extractor, Unit->getAddressByteSize(),
                                     Unit->getFormat());
    Decoded.InFrame =
        dwarf_loader_detail::readFrameLocation(Expression, IsFrameBase);
    auto It = Expression.begin();
    if (It == Expression.end() || It->isError()) {
      Decoded.Coordinate = StackCoordinate::Malformed;
      Result.push_back(Decoded);
      continue;
    }

    const uint8_t Code = It->getCode();
    const std::vector<uint64_t> Operands(It->getRawOperands().begin(),
                                         It->getRawOperands().end());
    ++It;
    const bool Complete = It == Expression.end();
    const dwarf_loader_detail::DecodedLocationExpression Shape =
        dwarf_loader_detail::decodeLocationExpressionShape(
            Code, Operands, Complete, IsFrameBase, DwarfStackPointerReg,
            DwarfFramePointerReg);
    Decoded.Coordinate = Shape.Base;
    Decoded.Offset = Shape.Offset;
    Result.push_back(Decoded);
  }
  return Result;
}

namespace {

bool containsPC(va_t PC, llvm::ArrayRef<std::pair<va_t, va_t>> AddressRanges) {
  return std::any_of(AddressRanges.begin(), AddressRanges.end(),
                     [&](const auto &Range) {
                       return PC >= Range.first && PC < Range.second;
                     });
}

std::optional<uint64_t> dwarfIntegerRegister(llvm::Triple::ArchType Arch,
                                             uint64_t Number) {
  if (Arch == llvm::Triple::aarch64 && Number <= 30)
    return a64reg::X0 + Number * (a64reg::X1 - a64reg::X0);
  if ((Arch == llvm::Triple::arm || Arch == llvm::Triple::thumb) && Number < 16)
    return armreg::R0 + Number * (armreg::R1 - armreg::R0);
  if (Arch == llvm::Triple::x86_64) {
    constexpr uint64_t Registers[] = {
        x86reg::RAX, x86reg::RDX, x86reg::RCX, x86reg::RBX,
        x86reg::RSI, x86reg::RDI, x86reg::RBP, x86reg::RSP,
        x86reg::R8,  x86reg::R9,  x86reg::R10, x86reg::R11,
        x86reg::R12, x86reg::R13, x86reg::R14, x86reg::R15};
    if (Number < std::size(Registers))
      return Registers[Number];
  }
  if (Arch == llvm::Triple::x86 && Number < 8)
    return x86reg::generalReg(Number);
  return std::nullopt;
}

using BitRead = DWARFDebugContext::WordBitRead;

// Concrete inline parameters may be emitted in reverse DIE order. Bind
// them by their direct origin in the same prototype, not by name or order.
static bool inlineWordBit(llvm::DWARFDie Scope, const BitRead &R,
                          unsigned Word) {
  using namespace llvm::dwarf;
  auto Origin = Scope.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
  if (!Origin || Origin.getTag() != DW_TAG_subprogram ||
      Origin.getDwarfUnit() != Scope.getDwarfUnit() ||
      !hasOrderedCPrototype(Origin) || Origin.find(DW_AT_declaration) ||
      Origin.find(DW_AT_abstract_origin) || Scope.find(DW_AT_specification))
    return false;
  auto Result = directType(Origin);
  if (Result && Result.getTag() == DW_TAG_typedef)
    Result = directType(Result);
  if (!baseEncoding(Result, 1, DW_ATE_boolean))
    return false;

  llvm::SmallVector<llvm::DWARFDie, 2> Args;
  for (auto A : Origin.children()) {
    if (A.getTag() == DW_TAG_unspecified_parameters)
      return false;
    if (A.getTag() == DW_TAG_formal_parameter) {
      if (Args.size() == 2 || A.find(DW_AT_artificial))
        return false;
      Args.push_back(A);
    }
  }
  if (Args.size() != 2 ||
      (!baseEncoding(directType(Args[0]), Word, DW_ATE_signed) &&
       !baseEncoding(directType(Args[0]), Word, DW_ATE_unsigned)))
    return false;
  const auto Pointer = directType(Args[1]);
  if (!Pointer || Pointer.getTag() != DW_TAG_pointer_type ||
      toUnsigned(Pointer.find(DW_AT_byte_size), 0) != Word)
    return false;
  auto T = directType(Pointer);
  bool Volatile = false, Const = false;
  for (unsigned I = 0; I != 2 && T; ++I, T = directType(T)) {
    Volatile |= T.getTag() == DW_TAG_volatile_type;
    Const |= T.getTag() == DW_TAG_const_type;
  }
  if (!Const || !Volatile || !baseEncoding(T, Word, DW_ATE_unsigned))
    return false;

  llvm::DWARFDie Number, Address;
  for (auto A : Scope.children()) {
    if (A.getTag() == DW_TAG_unspecified_parameters)
      return false;
    if (A.getTag() != DW_TAG_formal_parameter)
      continue;
    if (A.find(DW_AT_type) || A.find(DW_AT_specification) ||
        A.find(DW_AT_artificial))
      return false;
    const auto Ref = A.getAttributeValueAsReferencedDie(DW_AT_abstract_origin);
    if (Ref == Args[0] && !Number)
      Number = A;
    else if (Ref == Args[1] && !Address)
      Address = A;
    else
      return false;
  }
  if (!Number || !Address || R.Bit > 31 ||
      !entryLocationIs(Number, DW_AT_location, R.PC,
                       {uint8_t(DW_OP_lit0 + R.Bit), DW_OP_stack_value}))
    return false;
  const auto Arch = Word == 8 ? llvm::Triple::x86_64 : llvm::Triple::x86;
  unsigned Reg = 0;
  while (Reg < 16 && dwarfIntegerRegister(Arch, Reg) != R.Base)
    ++Reg;
  if (Reg == 16)
    return false;
  if (!R.Displacement)
    return entryLocationIs(Address, DW_AT_location, R.PC,
                           {uint8_t(DW_OP_reg0 + Reg)});
  uint8_t Expr[12] = {uint8_t(DW_OP_breg0 + Reg)};
  const auto N = llvm::encodeSLEB128(R.Displacement, Expr + 1);
  Expr[N + 1] = DW_OP_stack_value;
  return entryLocationIs(Address, DW_AT_location, R.PC, {Expr, N + 2});
}

} // namespace

std::vector<size_t> DWARFDebugContext::embeddedVolatileBitReads(
    const BinaryImage &Image, std::span<const WordBitRead> Reads) {
  using namespace llvm::dwarf;
  if (Reads.empty() || !((Image.Arch == Arch::X86 && Image.is32Bit()) ||
                         (Image.Arch == Arch::X64 && Image.is64Bit())))
    return {};
  const unsigned Word = Image.getPointerSize();
  struct Candidate {
    size_t Index;
    bool Seen = false;
    bool Matches = false;
  };
  // embeddedCDefinitions needs sorted entry addresses. Most entries
  // contain only one or two candidate instructions.
  std::map<va_t, llvm::SmallDenseMap<va_t, Candidate, 4>> ByEntry;
  for (const auto &[I, R] : llvm::enumerate(Reads)) {
    auto [It, Added] = ByEntry[R.Entry].try_emplace(R.PC, Candidate{I});
    if (!Added)
      It->second.Seen = true;
  }
  std::vector<va_t> Entries;
  Entries.reserve(ByEntry.size());
  for (const auto &KV : ByEntry)
    Entries.push_back(KV.first);
  const auto Found =
      embeddedCDefinitions(Image, Entries, [&](va_t Entry, llvm::DWARFDie Die) {
        auto &Sites = ByEntry.at(Entry);
        llvm::SmallVector<llvm::DWARFDie, 8> Scopes{Die};
        while (!Scopes.empty()) {
          for (auto S : Scopes.pop_back_val().children()) {
            if (S.getTag() == DW_TAG_lexical_block) {
              Scopes.push_back(S);
              continue;
            }
            if (S.getTag() != DW_TAG_inlined_subroutine)
              continue;
            Scopes.push_back(S);
            // A concrete scope must begin at and cover the complete load.
            const auto PC = toAddress(S.find(DW_AT_low_pc));
            if (!PC)
              continue;
            auto At = Sites.find(*PC);
            if (At == Sites.end() ||
                llvm::any_of(S.children(), [](llvm::DWARFDie D) {
                  return D.getTag() == DW_TAG_inlined_subroutine;
                }))
              continue;
            // Even a conflicting leaf with an unrelated prototype makes
            // the concrete location ambiguous. Never take the first hit.
            auto &Site = At->second;
            if (Site.Seen) {
              Site.Matches = false;
              continue;
            }
            Site.Seen = true;
            const auto &R = Reads[Site.Index];
            uint64_t Low, High, Index;
            if (!S.find(DW_AT_ranges) && S.getLowAndHighPC(Low, High, Index) &&
                Low == R.PC && High > Low && R.Size && R.Size <= High - Low &&
                inlineWordBit(S, R, Word))
              Site.Matches = true;
          }
        }
        return llvm::any_of(Sites,
                            [](const auto &KV) { return KV.second.Matches; });
      });
  std::vector<size_t> Matches;
  for (va_t Entry : Found)
    for (const auto &KV : ByEntry.at(Entry))
      if (KV.second.Matches)
        Matches.push_back(KV.second.Index);
  return Matches;
}

void DWARFDebugContext::Impl::parseLocalVariable(
    llvm::DWARFDie Die, bool IsParam, bool OwnParameter,
    llvm::ArrayRef<AddressRange> ScopeRanges,
    std::vector<LocalObject> &Objects) const {
  auto TypeDie = declaredTypeDie(Die);
  TypeRef Type =
      TypeDie.isValid() ? convertDwarfType(TypeDie) : NdType::makeInt(4);

  LocalObject Object;
  if (const char *Name = Die.getName(llvm::DINameKind::ShortName))
    Object.Variable.Name = Name;
  Object.Variable.Type = std::move(Type);
  Object.Variable.IsParam = IsParam;
  Object.OwnParameter = OwnParameter;
  Object.ScopeRanges.assign(ScopeRanges.begin(), ScopeRanges.end());
  Object.Locations = decodeLocations(Die, llvm::dwarf::DW_AT_location,
                                     Die.getDwarfUnit(), false);
  if (!Object.Locations.empty())
    Objects.push_back(std::move(Object));
}

void DWARFDebugContext::Impl::parseGlobalVariable(llvm::DWARFDie Die,
                                                  llvm::DWARFUnit *Unit) {
  // One that is only declared here has no place.
  if (!Die.find(llvm::dwarf::DW_AT_location))
    return;
  auto TypeDie = declaredTypeDie(Die);
  TypeRef Type =
      TypeDie.isValid() ? convertDwarfType(TypeDie) : NdType::makeInt(4);
  // A compiler can describe a class's virtual table by an artificial
  // pointer on its declaration. The definition's location is the table,
  // not a pointer-sized object there. Leave its extent to the ABI.
  if (Type && Type->Kind == NdTypeKind::Ptr &&
      llvm::dwarf::toUnsigned(
          Die.findRecursively(llvm::dwarf::DW_AT_artificial), 0))
    if (const char *Link = Die.getName(llvm::DINameKind::LinkageName);
        Link && isItaniumTableSymbol(Link))
      return;
  std::optional<uint64_t> Size = declaredTypeSize(Type);
  if (!Size && TypeDie.isValid())
    Size = largeObjectBytes(TypeDie);
  if (!Size)
    return;

  llvm::Expected<llvm::DWARFLocationExpressionsVector> Locations =
      locationsOf(Die, llvm::dwarf::DW_AT_location);
  if (!Locations) {
    llvm::consumeError(Locations.takeError());
    return;
  }
  if (Locations->size() != 1 || Locations->front().Range)
    return;

  const llvm::DWARFLocationExpression &Location = Locations->front();
  llvm::StringRef Bytes(reinterpret_cast<const char *>(Location.Expr.data()),
                        Location.Expr.size());
  llvm::DataExtractor Extractor(Bytes, Unit->isLittleEndian(),
                                Unit->getAddressByteSize());
  llvm::DWARFExpression Expression(Extractor, Unit->getAddressByteSize(),
                                   Unit->getFormat());
  auto It = Expression.begin();
  if (It == Expression.end() || It->isError())
    return;
  const uint8_t Code = It->getCode();
  const std::vector<uint64_t> Operands(It->getRawOperands().begin(),
                                       It->getRawOperands().end());
  ++It;
  if (It != Expression.end() || Operands.size() != 1)
    return;

  std::optional<va_t> Address;
  if (Code == llvm::dwarf::DW_OP_addr) {
    // A relocatable object's relocation gives the operand, which the bytes of
    // the expression do not hold: it is read where it lies in its section.
    const llvm::DWARFDataExtractor Section = Unit->getDebugInfoExtractor();
    const auto Block =
        llvm::dwarf::toBlock(Die.find(llvm::dwarf::DW_AT_location));
    const uint8_t *const Start = Section.getData().bytes_begin();
    const uint8_t *const End = Section.getData().bytes_end();
    if (Block && Block->data() >= Start && Block->data() < End) {
      uint64_t Operand = Block->data() - Start + 1;
      Address = Section.getRelocatedAddress(&Operand);
    } else {
      Address = Operands[0];
    }
  } else if (Code == llvm::dwarf::DW_OP_addrx &&
             Operands[0] <= std::numeric_limits<uint32_t>::max()) {
    if (auto Resolved =
            Unit->getAddrOffsetSectionItem(static_cast<uint32_t>(Operands[0])))
      Address = Resolved->Address;
  }
  if (!Address)
    return;

  DataObjectSym Object;
  if (const char *Name = Die.getName(llvm::DINameKind::ShortName))
    Object.Name = Name;
  Object.Addr = *Address;
  Object.Size = *Size;
  Object.IsBuffer = Type->Kind == NdTypeKind::Array;
  if (TypeDie.isValid())
    Object.Type = std::move(Type);
  DataObjects.push_back(std::move(Object));
}

void DWARFDebugContext::Impl::parseFunctionLocals(
    llvm::DWARFDie Die, llvm::ArrayRef<AddressRange> ScopeRanges,
    std::vector<LocalObject> &Objects) const {
  std::function<void(llvm::DWARFDie, const std::vector<AddressRange> &)> Walk =
      [&](llvm::DWARFDie Scope, const std::vector<AddressRange> &Ranges) {
        for (llvm::DWARFDie Child : Scope.children()) {
          const auto Tag = Child.getTag();
          if (Tag == llvm::dwarf::DW_TAG_variable ||
              Tag == llvm::dwarf::DW_TAG_formal_parameter) {
            const bool IsParam = Tag == llvm::dwarf::DW_TAG_formal_parameter;
            parseLocalVariable(Child, IsParam, IsParam && Scope == Die, Ranges,
                               Objects);
            continue;
          }
          if (Tag != llvm::dwarf::DW_TAG_lexical_block &&
              Tag != llvm::dwarf::DW_TAG_inlined_subroutine)
            continue;

          std::vector<AddressRange> ChildRanges = Ranges;
          llvm::Expected<llvm::DWARFAddressRangesVector> RawChildRanges =
              Child.getAddressRanges();
          if (!RawChildRanges) {
            llvm::consumeError(RawChildRanges.takeError());
            LocalObject Poison;
            Poison.Variable.Type = NdType::makeInt(1, false);
            Poison.ScopeRanges = Ranges;
            Poison.Locations.push_back(
                Location{std::nullopt, StackCoordinate::Malformed, 0});
            Poison.Unread = true;
            Objects.push_back(std::move(Poison));
            continue;
          }
          if (!RawChildRanges->empty()) {
            ChildRanges.clear();
            for (const llvm::DWARFAddressRange &ChildRange : *RawChildRanges) {
              if (!ChildRange.valid() || ChildRange.LowPC >= ChildRange.HighPC)
                continue;
              for (const AddressRange &ParentRange : Ranges) {
                const va_t Low = std::max(ChildRange.LowPC, ParentRange.first);
                const va_t High =
                    std::min(ChildRange.HighPC, ParentRange.second);
                if (Low < High)
                  ChildRanges.emplace_back(Low, High);
              }
            }
          }
          if (!ChildRanges.empty())
            Walk(Child, ChildRanges);
        }
      };
  Walk(Die, std::vector<AddressRange>(ScopeRanges.begin(), ScopeRanges.end()));
}

void DWARFDebugContext::Impl::parseFunction(llvm::DWARFDie Die,
                                            llvm::DWARFUnit *Unit,
                                            bool UnitDescribesSignatures,
                                            RecordSignatureTypes &Records) {
  llvm::Expected<llvm::DWARFAddressRangesVector> DwarfRanges =
      Die.getAddressRanges();
  if (!DwarfRanges) {
    llvm::consumeError(DwarfRanges.takeError());
    return;
  }
  // GNU as describes an assembly routine by its label as it is, bit 0 and
  // all; its code lies at the even address, where every other label has it.
  const va_t InstructionSet = labelsTellInstructionSet(MachineArch) ? 1 : 0;
  std::vector<AddressRange> Ranges;
  for (llvm::DWARFAddressRange &Range : *DwarfRanges) {
    Range.LowPC &= ~InstructionSet;
    Range.HighPC &= ~InstructionSet;
    if (Range.valid() && Range.LowPC < Range.HighPC)
      Ranges.emplace_back(Range.LowPC, Range.HighPC);
  }
  if (Ranges.empty())
    return;
  // A function in parts, as GCC's hot/cold partitioning makes it, lists them
  // in DW_AT_ranges with the part it is entered at first, which need not be
  // the lowest: the linker places `.text.unlikely` before `.text`.  An
  // address-form DW_AT_entry_pc inside the ranges states the entry outright.
  va_t Addr = Ranges.front().first;
  if (const std::optional<uint64_t> EntryPC =
          llvm::dwarf::toAddress(Die.find(llvm::dwarf::DW_AT_entry_pc))) {
    const va_t Entry = *EntryPC & ~InstructionSet;
    if (llvm::any_of(Ranges, [&](const AddressRange &Range) {
          return Range.first <= Entry && Entry < Range.second;
        }))
      Addr = Entry;
  }
  std::sort(Ranges.begin(), Ranges.end());
  // The function's extent is the part it is entered at; the ranges keep the
  // others (functionsContaining).
  va_t High = Addr;
  for (const AddressRange &Range : Ranges)
    if (Range.first <= Addr && Addr < Range.second)
      High = std::max(High, Range.second);

  FunctionSym Sym;
  Sym.Addr = Addr;
  Sym.Size = High - Addr;
  if (auto Name = Die.getName(llvm::DINameKind::ShortName))
    Sym.Name = Name;
  else if (auto Link = Die.getName(llvm::DINameKind::LinkageName))
    Sym.Name = Link;
  else
    return;

  AuthenticatedReturnValueState ReturnState;
  const DeclaredTypeResolution ReturnType = resolveDeclaredType(Die);
  if (auto Go = goReturnValue(Die, Addr, Records)) {
    Sym.ReturnType = std::move(Go->first);
    ReturnState = Go->second;
  } else if (ReturnType.TheStatus == DeclaredTypeResolution::Status::Found &&
             isUnstatedType(ReturnType.TypeDie)) {
    // An assembler knows its routines' names and extents alone.  As below, the
    // return stays unknown.
  } else if (ReturnType.TheStatus == DeclaredTypeResolution::Status::Absent &&
             !UnitDescribesSignatures && !describesOwnSignature(Die)) {
    // A unit built with line tables only (rustc's -Cdebuginfo=1, clang's
    // -gline-tables-only, gcc's -g1) names its functions and records the type
    // of none: its silence about this return is no void return.  The return
    // stays unknown, no type as a names-only provider leaves it, and so does
    // the declaration it would complete.
  } else if (ReturnType.TheStatus == DeclaredTypeResolution::Status::Absent) {
    // DWARF encodes a source-level void return by omitting DW_AT_type.
    ReturnState = {AuthenticatedReturnKind::NoValue, 0};
    Sym.ReturnType = NdType::makeVoid();
  } else if (ReturnType.TheStatus == DeclaredTypeResolution::Status::Found) {
    ReturnState = classifyReturnValue(ReturnType.TypeDie);
    Sym.ReturnType = signatureType(ReturnType.TypeDie, Records);
    if (!Sym.ReturnType || Sym.ReturnType->Kind == NdTypeKind::Unknown)
      ReturnState = {};
  } else {
    // A present but malformed reference is not evidence of void.
    Sym.ReturnType = std::make_shared<NdType>();
  }
  const bool Go = ofGoUnit(Die);
  for (const llvm::DWARFDie Child : listedParameters(Die)) {
    if (Child.getTag() == llvm::dwarf::DW_TAG_unspecified_parameters) {
      Sym.IsVariadic = true;
      continue;
    }
    if (Go && goResult(Child))
      continue;
    // A pack's parameters have its name (namePackParameters).
    std::string Name;
    if (const char *RawName = Child.getName(llvm::DINameKind::ShortName))
      Name = RawName;
    else if (const llvm::DWARFDie Pack = Child.getParent();
             Pack.getTag() == llvm::dwarf::DW_TAG_GNU_formal_parameter_pack)
      if (const char *PackName = Pack.getName(llvm::DINameKind::ShortName))
        Name = PackName;
    auto ParamDie = declaredTypeDie(Child);
    TypeRef Type =
        ParamDie.isValid() ? signatureType(ParamDie, Records) : nullptr;
    Sym.Params.emplace_back(std::move(Name), std::move(Type));
  }
  namePackParameters(Sym.Params);
  // What the DIE lists is what the declared function takes.  No convention
  // places it where the code takes something else.
  const auto EntryRange =
      llvm::find_if(*DwarfRanges, [&](const llvm::DWARFAddressRange &Range) {
        return Range.LowPC <= Addr && Addr < Range.HighPC;
      });
  Sym.PlatformConvention =
      platformConvention(Die) &&
      !changedParameters(Die, EntryRange->SectionIndex, Addr);
  if (goRegisterABIFunction(Die, Addr))
    Sym.CallConv = DebugCallConv::GoRegisterABI;
  Sym.ParamEntryLocations = parameterEntryLocations(Die, Addr);

  FunctionInfo &Info = Functions[Addr];
  Info = FunctionInfo{};
  Info.Ranges = Ranges;
  Info.FrameBases =
      decodeLocations(Die, llvm::dwarf::DW_AT_frame_base, Unit, true);
  Info.LocalDieOffset = InfoBase + Die.getOffset();
  Info.HasLocalDie = true;

  SubprogramExtents.insert(Addr, Ranges);
  ReturnValueStates[Addr] = ReturnState;
  Unordered.push_back(std::move(Sym));
}

size_t DWARFDebugContext::Impl::parseUnits(llvm::DWARFContext &Reader,
                                           size_t Begin, size_t End,
                                           uint64_t Bytes, bool Apart) {
  const auto Units = Reader.info_section_units();
  for (uint64_t Read = 0; Begin < End && Read < Bytes; ++Begin) {
    const auto &CU = Units.begin()[Begin];
    Read += CU->getLength();
    // DWARF 5 keeps the type units among the others.
    if (CU->isTypeUnit())
      continue;
    auto Root = CU->getUnitDIE(false);
    if (!Root.isValid())
      continue;
    if (Apart && mayNameOtherUnits(*CU))
      break;
    // Go tells its functions apart by the file that declares them and by where
    // their parameters enter.
    if (ofGoUnit(Root)) {
      needLines();
      needLocations();
    }
    RecordSignatureTypes Records;
    const bool UnitDescribesSignatures = unitDescribesSignatures(Root);
    const bool RecordsDeclare = recordsDeclare(Root);

    std::function<void(llvm::DWARFDie)> Walk = [&](llvm::DWARFDie Die) {
      if (!Die.isValid())
        return;
      switch (Die.getTag()) {
      case llvm::dwarf::DW_TAG_subprogram:
        parseFunction(Die, CU.get(), UnitDescribesSignatures, Records);
        return;
      case llvm::dwarf::DW_TAG_variable:
        parseGlobalVariable(Die, CU.get());
        break;
      // No function or object is declared in these, whose children are the
      // most of a unit's DIEs.
      case llvm::dwarf::DW_TAG_array_type:
      case llvm::dwarf::DW_TAG_enumeration_type:
      case llvm::dwarf::DW_TAG_subroutine_type:
        return;
      case llvm::dwarf::DW_TAG_structure_type:
      case llvm::dwarf::DW_TAG_union_type:
        if (!RecordsDeclare)
          return;
        break;
      default:
        break;
      }
      for (auto Child : Die.children())
        Walk(Child);
    };
    Walk(Root);
  }
  return Begin;
}

size_t
DWARFDebugContext::Impl::parseUnitsApart(const llvm::DWARFObject &Whole,
                                         llvm::ArrayRef<uint64_t> Offsets,
                                         size_t Begin, size_t End) {
  // LLVM's reader keeps the DIEs and the abbreviations of every unit it has
  // read, some eight times the bytes they come from, and nothing refers to
  // them once a unit is parsed.  What one makes of a few units stays in the
  // cache, where the next one takes its room over.
  while (Begin < End && !Offsets.empty()) {
    size_t Next = Begin + 1;
    while (Next < End && Offsets[Next + 1] - Offsets[Begin] <=
                             ::neverd::limits::debug::kDWARFLoadWindowBytes)
      ++Next;
    const auto Reader = openDWARFUnits(Whole, Offsets[Begin], Offsets[Next]);
    if (!Reader || Reader->getNumCompileUnits() != Next - Begin)
      break;
    InfoBase = Offsets[Begin];
    Begin += parseUnits(*Reader, 0, Next - Begin,
                        std::numeric_limits<uint64_t>::max(), /*Apart=*/true);
    InfoBase = 0;
    if (Begin != Next)
      break;
  }
  return Begin;
}

void DWARFDebugContext::Impl::parseUnitsInBatches(
    const llvm::object::ObjectFile &Object, size_t Begin, size_t End) {
  // One reader for units that name entries of each other.  What it keeps of
  // those it has read a fresh one takes over.  That reads every unit's header
  // again, so a large file gets a few readers rather than one for each so many
  // bytes, and a relocatable object, whose relocations it would read again as
  // well, only the one.
  const size_t Units = DwarfCtx->getNumCompileUnits();
  uint64_t Batch = std::numeric_limits<uint64_t>::max();
  if (Units && !Object.isRelocatableObject())
    Batch = std::max(
        ::neverd::limits::debug::kDWARFLoadBatchBytes,
        DwarfCtx->info_section_units().begin()[Units - 1]->getNextUnitOffset() /
            ::neverd::limits::debug::kDWARFLoadBatches);
  while ((Begin = parseUnits(*DwarfCtx, Begin, End, Batch)) < End) {
    auto Fresh = openDWARF(Object);
    if (Fresh && Fresh->getNumCompileUnits() == Units)
      DwarfCtx = std::move(Fresh);
    else
      Batch = std::numeric_limits<uint64_t>::max();
  }
}

void DWARFDebugContext::Impl::parseCompileUnits(
    const llvm::object::ObjectFile &InputObject) {
  const auto ObjectData = InputObject.getMemoryBufferRef();
  const size_t Units = DwarfCtx->getNumCompileUnits();
  // Independent contexts would each decompress the entire debug section.
  // Keep compressed inputs with one reader, on one thread, rather than
  // multiplying their time and peak memory.
  const bool Compressed =
      llvm::any_of(InputObject.sections(), [](auto Section) {
        if (Section.isCompressed())
          return true;
        auto Name = Section.getName();
        if (!Name) {
          llvm::consumeError(Name.takeError());
          return true;
        }
        return Name->starts_with(".zdebug_");
      });
  // A DWARFContext lazily fills cross-unit, abbreviation and line caches.
  // Each worker owns its object/context and output; sharing just the mapped
  // bytes avoids racing those caches. Small images stay on the calling thread.
  const unsigned Workers =
      !Compressed && Units >= 8 &&
              ObjectData.getBufferSize() >=
                  ::neverd::limits::debug::
                      kDWARFLoaderDWARFDebugContextImplParseCompileUnitsWorkersObjectDataGetBufferSizeLimit
          ? static_cast<unsigned>(
                std::min<size_t>(workerThreadCount(), Units / 4))
          : 1;
  // Where the units start and the last one ends, but of a relocatable object,
  // which may have several sections of them.
  std::vector<uint64_t> Offsets;
  if (Units && !InputObject.isRelocatableObject()) {
    Offsets.reserve(Units + 1);
    for (const auto &Unit : DwarfCtx->info_section_units()) {
      Offsets.push_back(Unit->getOffset());
      if (Offsets.size() == Units)
        Offsets.push_back(Unit->getNextUnitOffset());
    }
  }
  bool Parsed = false;
  if (Workers > 1) {
    std::vector<std::unique_ptr<Impl>> Parts(Workers);
    std::atomic<unsigned> Next{0};
    auto Parse = [&] {
      const unsigned I = Next.fetch_add(1, std::memory_order_relaxed);
      auto Object = llvm::object::ObjectFile::createObjectFile(ObjectData);
      if (!Object) {
        llvm::consumeError(Object.takeError());
        return;
      }
      auto Part = std::make_unique<Impl>();
      Part->MachineArch = MachineArch;
      Part->ChangedCopies = ChangedCopies;
      Part->Expanded = Expanded;
      Part->DwarfStackPointerReg = DwarfStackPointerReg;
      Part->DwarfFramePointerReg = DwarfFramePointerReg;
      Part->AuthenticatedObjectExtents = AuthenticatedObjectExtents;
      const size_t End = Units * (I + 1) / Workers;
      if (const size_t Left = Part->parseUnitsApart(
              DwarfCtx->getDWARFObj(), Offsets, Units * I / Workers, End);
          Left < End) {
        Part->DwarfCtx = openDWARF(**Object);
        if (!Part->DwarfCtx || Part->DwarfCtx->getNumCompileUnits() != Units)
          return;
        Part->parseUnitsInBatches(**Object, Left, End);
      }
      // No lazy LLVM reader escapes the worker. Published facts own their
      // names, types and locations; the main context remains the query reader.
      Part->DwarfCtx.reset();
      Parts[I] = std::move(Part);
    };
    runWithLargeStackThreads(Workers, Parse);
    Parsed = std::all_of(Parts.begin(), Parts.end(),
                         [](const auto &Part) { return bool(Part); });
    if (Parsed) {
      auto Merge = [](auto &Into, auto &From) {
        for (auto &[Key, Value] : From)
          Into.insert_or_assign(Key, std::move(Value));
      };
      // Source order, including duplicate entries, is identical to serial
      // ingestion. The global extent index sees every DIE before it decides
      // whether any object's bounds or return type can be trusted.
      for (auto &Part : Parts) {
        Merge(ReturnValueStates, Part->ReturnValueStates);
        Merge(Functions, Part->Functions);
        std::move(Part->Unordered.begin(), Part->Unordered.end(),
                  std::back_inserter(Unordered));
        DataObjects.insert(DataObjects.end(),
                           std::make_move_iterator(Part->DataObjects.begin()),
                           std::make_move_iterator(Part->DataObjects.end()));
        SubprogramExtents.append(std::move(Part->SubprogramExtents));
      }
    }
  }
  // What the main context keeps of the units read through it.
  bool KeepsUnits = false;
  if (!Parsed) {
    const size_t Left =
        parseUnitsApart(DwarfCtx->getDWARFObj(), Offsets, 0, Units);
    KeepsUnits = Left < Units;
    if (Compressed)
      parseUnits(*DwarfCtx, Left, Units, std::numeric_limits<uint64_t>::max());
    else
      parseUnitsInBatches(InputObject, Left, Units);
  }

  SubprogramExtents.finalize();
  // Functions at one address keep the order the units list them in.
  std::vector<std::pair<va_t, size_t>> Order;
  Order.reserve(Unordered.size());
  for (const FunctionSym &Function : Unordered)
    Order.emplace_back(Function.Addr, Order.size());
  llvm::sort(Order);
  FuncList.reserve(Unordered.size());
  for (const auto &[Addr, Listed] : Order)
    FuncList.push_back(std::move(Unordered[Listed]));
  Unordered.clear();
  indexFunctionRanges();
  indexDataObjects();
  // The units parsed above keep every DIE. Signatures and frame bases no
  // longer reference them, so the next query starts from the mapped file.
  if (KeepsUnits)
    if (auto Fresh = openDWARF(InputObject))
      DwarfCtx = std::move(Fresh);
}

template <typename Read>
std::shared_ptr<const Read>
DWARFDebugContext::Impl::RecentlyRead<Read>::find(va_t Entry) {
  const auto Found = llvm::find_if(
      Functions, [&](const auto &Function) { return Function.first == Entry; });
  if (Found == Functions.end())
    return nullptr;
  std::rotate(Functions.begin(), Found, std::next(Found));
  return Functions.front().second;
}

template <typename Read>
std::shared_ptr<const Read> DWARFDebugContext::Impl::RecentlyRead<Read>::get(
    va_t Entry, llvm::function_ref<void(Read &)> Fill) {
  {
    std::lock_guard<std::mutex> Guard(Mutex);
    if (auto Found = find(Entry))
      return Found;
  }
  // Read without the lock, which every other worker's queries take.
  auto New = std::make_shared<Read>();
  Fill(*New);
  std::shared_ptr<const Read> Oldest;
  std::lock_guard<std::mutex> Guard(Mutex);
  // Another worker may have read it meanwhile.
  if (auto Found = find(Entry))
    return Found;
  Functions.emplace_front(Entry, std::move(New));
  if (Functions.size() >
      size_t(workerThreadCount()) *
          ::neverd::limits::debug::kDWARFRecentLocalsPerWorker) {
    Oldest = std::move(Functions.back().second);
    Functions.pop_back();
  }
  return Functions.front().second;
}

DWARFDebugContext::Impl::FunctionLocals
DWARFDebugContext::Impl::localsFor(va_t Entry,
                                   const FunctionInfo &Function) const {
  return RecentLocals.get(Entry, [&](std::vector<LocalObject> &Locals) {
    if (Function.HasLocalDie && Readers)
      Readers->withDIE(Function.LocalDieOffset, [&](llvm::DWARFDie Die) {
        if (Die.isValid())
          parseFunctionLocals(Die, Function.Ranges, Locals);
      });
  });
}

/// What the frame address of a function is above the stack pointer it is
/// entered with, where the image does not say: a call on x86 has pushed the
/// return address between them.
static std::optional<int64_t> frameAddressAtEntry(llvm::Triple::ArchType Arch) {
  switch (Arch) {
  case llvm::Triple::x86:
    return 4;
  case llvm::Triple::x86_64:
    return 8;
  case llvm::Triple::arm:
  case llvm::Triple::armeb:
  case llvm::Triple::thumb:
  case llvm::Triple::thumbeb:
  case llvm::Triple::aarch64:
  case llvm::Triple::aarch64_be:
  case llvm::Triple::mips:
  case llvm::Triple::mipsel:
  case llvm::Triple::mips64:
  case llvm::Triple::mips64el:
  case llvm::Triple::ppc:
  case llvm::Triple::ppcle:
  case llvm::Triple::ppc64:
  case llvm::Triple::ppc64le:
  case llvm::Triple::riscv32:
  case llvm::Triple::riscv64:
    return 0;
  default:
    return std::nullopt;
  }
}

void DWARFDebugContext::Impl::readFrame(va_t Entry,
                                        const FunctionInfo &Function,
                                        FrameVariables &Frame) const {
  using Kind = FrameLocation::Kind;
  using Base = FrameLocation::Base;
  FrameRegisters Registers = Function.Registers;
  if (!Registers.FrameAddress)
    Registers.FrameAddress = frameAddressAtEntry(MachineArch);

  // A frame base in several parts is none that holds everywhere.
  std::optional<int64_t> FrameBase;
  const auto Place =
      [&](const FrameLocation &Location) -> std::optional<int64_t> {
    if (Location.Where != Kind::Placed)
      return std::nullopt;
    std::optional<int64_t> From = FrameBase;
    if (Location.From == Base::FrameAddress) {
      From = Registers.FrameAddress;
    } else if (Location.From == Base::Register) {
      const auto Known = Registers.held(Location.Register);
      From = Known ? Known->Displacement : std::nullopt;
    }
    int64_t Result;
    if (!From || llvm::AddOverflow(*From, Location.Offset, Result))
      return std::nullopt;
    return Result;
  };
  if (Function.FrameBases.size() == 1) {
    const FrameLocation &Stated = Function.FrameBases.front().InFrame;
    if (Stated.From != Base::FrameBase)
      FrameBase = Place(Stated);
    // Clang names the stack pointer's place by the frame address where calls
    // push their arguments.
    if (FrameBase && Stated.From == Base::FrameAddress && Stated.Offset < 0 &&
        Registers.StackPointer)
      Registers.StackPointer->Displacement = FrameBase;
  }
  // A register that knows nothing of the frame points to what a parameter was
  // passed by.
  const auto PointsOut = [&](const FrameLocation &Location) {
    return Location.Where == Kind::Placed && Location.From == Base::Register &&
           Registers.StackPointer && !Registers.held(Location.Register);
  };

  const FunctionLocals Locals = localsFor(Entry, Function);
  bool OutOfFrame = false;
  FrameVariables Found;
  for (const LocalObject &Object : *Locals) {
    if (Object.Unread) {
      Found.addUnread();
      continue;
    }
    VariableSym Variable = Object.Variable;
    Variable.IsParam = Object.OwnParameter;
    llvm::SmallVector<int64_t, 2> Places;
    for (const Location &Location : Object.Locations) {
      if (Location.InFrame.Where == Kind::Outside ||
          (Variable.IsParam && PointsOut(Location.InFrame)))
        continue;
      const std::optional<int64_t> At = Place(Location.InFrame);
      if (!At) {
        Found.addElsewhere(Variable);
        continue;
      }
      if (llvm::is_contained(Places, *At))
        continue;
      Places.push_back(*At);
      // Above the stack pointer at the entry begins the caller's frame, where
      // only its arguments are.
      int64_t End;
      if (!Variable.IsParam &&
          (llvm::AddOverflow(*At,
                             static_cast<int64_t>(
                                 declaredTypeSize(Variable.Type).value_or(1)),
                             End) ||
           End > 0))
        OutOfFrame = true;
      Found.add(*At, Variable);
    }
  }
  // Places that lie there tell that the registers do not stand where they
  // were taken to.
  if (OutOfFrame)
    return;
  Found.settle();
  Frame = std::move(Found);
}

void DWARFDebugContext::readFrameRegisters(const BinaryImage &Image) {
  if (!PImpl || !PImpl->Loaded)
    return;
  const FrameRegisterReader Reader(Image);
  std::vector<std::pair<va_t, Impl::FunctionInfo *>> Undescribed;
  for (auto &[Entry, Function] : PImpl->Functions) {
    Function.Registers = Reader.at(Entry);
    if (!Function.Registers.StackPointer)
      Undescribed.emplace_back(Entry, &Function);
  }
  if (Undescribed.empty() || !PImpl->DwarfCtx)
    return;
  // An image that unwinds by tables of another kind, as ARM's do, leaves the
  // call frame instructions to the debug information.
  auto Frames = PImpl->DwarfCtx->getDebugFrame();
  if (!Frames) {
    llvm::consumeError(Frames.takeError());
    return;
  }
  std::map<va_t, const llvm::dwarf::FDE *> Descriptions;
  for (const llvm::dwarf::FrameEntry &Entry : (*Frames)->entries())
    if (const auto *FDE = llvm::dyn_cast<llvm::dwarf::FDE>(&Entry))
      if (const auto [Known, New] =
              Descriptions.try_emplace(FDE->getInitialLocation(), FDE);
          !New)
        Known->second = nullptr;
  for (const auto &[Entry, Function] : Undescribed)
    if (const auto Found = Descriptions.find(Entry);
        Found != Descriptions.end() && Found->second)
      Function->Registers = frameRegisters(
          Image, Entry, Found->second->getAddressRange(),
          dwarf_loader_detail::frameAddressRules(*Found->second));
}

void DWARFDebugContext::Impl::indexDataObjects() {
  DataObjectByAddress.resize(DataObjects.size());
  for (size_t Index = 0; Index < DataObjects.size(); ++Index)
    DataObjectByAddress[Index] = Index;
  std::stable_sort(DataObjectByAddress.begin(), DataObjectByAddress.end(),
                   [&](size_t Left, size_t Right) {
                     return DataObjects[Left].Addr < DataObjects[Right].Addr;
                   });
  // Duplicate declarations may name one storage object. Agree once while
  // indexing, so every later name/type lookup sees the same evidence.
  for (size_t Begin = 0, End; Begin < DataObjectByAddress.size(); Begin = End) {
    End = Begin + 1;
    const auto &First = DataObjects[DataObjectByAddress[Begin]];
    TypeRef Type = First.Type;
    bool Conflict = false;
    while (End < DataObjectByAddress.size() &&
           DataObjects[DataObjectByAddress[End]].Addr == First.Addr) {
      const TypeRef &Other = DataObjects[DataObjectByAddress[End]].Type;
      if (Type && Other && !sameDeclaredType(Type, Other))
        Conflict = true;
      else if (!Type)
        Type = Other;
      ++End;
    }
    for (size_t I = Begin; I < End; ++I)
      DataObjects[DataObjectByAddress[I]].Type = Conflict ? nullptr : Type;
  }
}

const FunctionSym *DWARFDebugContext::Impl::functionAt(va_t Entry) const {
  const auto After =
      llvm::upper_bound(FuncList, Entry, [](va_t Addr, const FunctionSym &F) {
        return Addr < F.Addr;
      });
  if (After == FuncList.begin() || std::prev(After)->Addr != Entry)
    return nullptr;
  return &*std::prev(After);
}

void DWARFDebugContext::Impl::indexFunctionRanges() {
  FunctionRanges.clear();
  for (const auto &[Entry, Info] : Functions)
    for (const auto &[Begin, End] : Info.Ranges)
      if (Begin < End)
        FunctionRanges.push_back({Begin, End, Entry});
  std::sort(FunctionRanges.begin(), FunctionRanges.end(),
            [](const FunctionRange &A, const FunctionRange &B) {
              return A.Begin < B.Begin;
            });
  FunctionRangeEndsSoFar.resize(FunctionRanges.size());
  va_t Greatest = 0;
  for (size_t I = 0; I < FunctionRanges.size(); ++I)
    FunctionRangeEndsSoFar[I] = Greatest =
        std::max(Greatest, FunctionRanges[I].End);
}

llvm::SmallVector<va_t, 4>
DWARFDebugContext::Impl::functionsContaining(va_t PC) const {
  llvm::SmallVector<va_t, 4> Entries;
  // Of the ranges that start at or before PC, those that end after it
  // contain it; none does before the last range whose end so far is past PC.
  size_t I = std::upper_bound(FunctionRanges.begin(), FunctionRanges.end(), PC,
                              [](va_t Value, const FunctionRange &Range) {
                                return Value < Range.Begin;
                              }) -
             FunctionRanges.begin();
  while (I > 0 && FunctionRangeEndsSoFar[I - 1] > PC) {
    --I;
    if (FunctionRanges[I].End > PC)
      Entries.push_back(FunctionRanges[I].Entry);
  }
  std::sort(Entries.begin(), Entries.end());
  Entries.erase(std::unique(Entries.begin(), Entries.end()), Entries.end());
  return Entries;
}

VariableExtentLookup DWARFDebugContext::Impl::lookupLocal(
    va_t FuncAddr, va_t UsePC, int64_t Offset,
    StackCoordinate RequestedCoordinate) const {
  const FunctionInfo *Function = nullptr;
  va_t LocalEntry = FuncAddr;
  if (auto It = Functions.find(FuncAddr); It != Functions.end()) {
    if (SubprogramExtents.isAmbiguous(It->first))
      return VariableExtentLookup::ambiguous();
    Function = &It->second;
  } else {
    for (const va_t Entry : functionsContaining(FuncAddr)) {
      if (SubprogramExtents.isAmbiguous(Entry))
        return VariableExtentLookup::ambiguous();
      if (Function)
        return VariableExtentLookup::ambiguous();
      Function = &Functions.at(Entry);
      LocalEntry = Entry;
    }
  }
  if (!Function)
    return VariableExtentLookup::notFound();
  if (UsePC == InvalidVA || !containsPC(UsePC, Function->Ranges))
    return VariableExtentLookup::ambiguous();

  auto selectLocation = [&](llvm::ArrayRef<Location> Locations,
                            bool &Ambiguous) -> std::optional<Location> {
    std::vector<const Location *> Selected;
    for (const Location &Location : Locations)
      if (Location.Range && UsePC >= Location.Range->first &&
          UsePC < Location.Range->second)
        Selected.push_back(&Location);
    if (Selected.empty()) {
      for (const Location &Location : Locations)
        if (!Location.Range)
          Selected.push_back(&Location);
    }
    if (Selected.empty())
      return std::nullopt;

    const Location &First = *Selected.front();
    if (First.Coordinate == StackCoordinate::Malformed) {
      Ambiguous = true;
      return std::nullopt;
    }
    for (const Location *Location : Selected) {
      if (Location->Coordinate == StackCoordinate::Malformed ||
          Location->Coordinate != First.Coordinate ||
          Location->Offset != First.Offset) {
        Ambiguous = true;
        return std::nullopt;
      }
    }
    return First;
  };

  struct ResolvedObject {
    VariableSym Variable;
    int64_t Base = 0;
    int64_t End = 0;
  };
  std::vector<ResolvedObject> Objects;
  std::optional<VariableSym> RegisterVariable;
  const FunctionLocals Locals = localsFor(LocalEntry, *Function);
  for (const LocalObject &Object : *Locals) {
    if (!containsPC(UsePC, Object.ScopeRanges) ||
        !declaredTypeSize(Object.Variable.Type))
      continue;
    // An entry-value expression, stack object or register fragment is not
    // a whole live-register declaration. Its unsupported stack-coordinate
    // shape must not poison an unrelated register's exact declaration.
    if (RequestedCoordinate == StackCoordinate::Register &&
        llvm::none_of(Object.Locations, [&](const Location &L) {
          return L.Coordinate == StackCoordinate::Register &&
                 dwarfIntegerRegister(MachineArch, L.Offset) ==
                     uint64_t(Offset) &&
                 (!L.Range ||
                  (L.Range->first <= UsePC && UsePC < L.Range->second));
        }))
      continue;

    bool Ambiguous = false;
    std::optional<Location> SelectedLocation =
        selectLocation(Object.Locations, Ambiguous);
    if (Ambiguous)
      return VariableExtentLookup::ambiguous();
    if (!SelectedLocation ||
        SelectedLocation->Coordinate == StackCoordinate::NonStack)
      continue;

    StackCoordinate Coordinate = SelectedLocation->Coordinate;
    int64_t Base = SelectedLocation->Offset;
    if (RequestedCoordinate == StackCoordinate::Register) {
      if (Coordinate != StackCoordinate::Register ||
          dwarfIntegerRegister(MachineArch, Base) != uint64_t(Offset))
        continue;
      if (RegisterVariable &&
          !sameDeclaredType(RegisterVariable->Type, Object.Variable.Type))
        return VariableExtentLookup::ambiguous();
      RegisterVariable = Object.Variable;
      continue;
    }
    if (Coordinate == StackCoordinate::FrameBase) {
      std::optional<Location> FrameBase =
          selectLocation(Function->FrameBases, Ambiguous);
      int64_t AbsoluteBase = 0;
      if (Ambiguous || !FrameBase ||
          FrameBase->Coordinate == StackCoordinate::NonStack ||
          FrameBase->Coordinate == StackCoordinate::Register ||
          FrameBase->Coordinate == StackCoordinate::FrameBase ||
          FrameBase->Coordinate == StackCoordinate::Malformed ||
          llvm::AddOverflow(FrameBase->Offset, Base, AbsoluteBase))
        return VariableExtentLookup::ambiguous();
      Coordinate = FrameBase->Coordinate;
      Base = AbsoluteBase;
    }
    if (Coordinate != RequestedCoordinate)
      continue;

    const std::optional<uint64_t> Size = declaredTypeSize(Object.Variable.Type);
    if (!Size ||
        *Size > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
      return VariableExtentLookup::ambiguous();
    int64_t End = 0;
    if (llvm::AddOverflow(Base, static_cast<int64_t>(*Size), End))
      return VariableExtentLookup::ambiguous();

    ResolvedObject Resolved;
    Resolved.Variable = Object.Variable;
    Resolved.Variable.StackOffset = Base;
    Resolved.Base = Base;
    Resolved.End = End;
    Objects.push_back(std::move(Resolved));
  }

  if (RequestedCoordinate == StackCoordinate::Register)
    return RegisterVariable
               ? VariableExtentLookup::unique(std::move(*RegisterVariable))
               : VariableExtentLookup::notFound();

  std::vector<const ResolvedObject *> Candidates;
  for (const ResolvedObject &Object : Objects)
    if (Offset >= Object.Base && Offset <= Object.End)
      Candidates.push_back(&Object);
  if (Candidates.empty())
    return VariableExtentLookup::notFound();

  for (const ResolvedObject *Candidate : Candidates) {
    for (const ResolvedObject &Object : Objects) {
      const bool SameExtent =
          Candidate->Base == Object.Base && Candidate->End == Object.End;
      const bool ClosedOverlap =
          Candidate->Base <= Object.End && Object.Base <= Candidate->End;
      if (!SameExtent && ClosedOverlap)
        return VariableExtentLookup::ambiguous();
    }
  }

  const ResolvedObject *Chosen = Candidates.front();
  for (const ResolvedObject *Candidate : Candidates) {
    if (Candidate->Base != Chosen->Base || Candidate->End != Chosen->End)
      return VariableExtentLookup::ambiguous();
    if (!Candidate->Variable.Type ||
        Candidate->Variable.Type->Kind != NdTypeKind::Array)
      Chosen = Candidate;
  }
  return VariableExtentLookup::unique(Chosen->Variable);
}

// DebugContext interface

std::optional<FunctionSym> DWARFDebugContext::resolveFunction(va_t Addr) const {
  if (!PImpl || !PImpl->Loaded)
    return std::nullopt;
  if (const FunctionSym *Here = PImpl->functionAt(Addr))
    return *Here;

  const FunctionSym *Resolved = nullptr;
  for (const va_t Entry : PImpl->functionsContaining(Addr)) {
    const FunctionSym *Sym = PImpl->functionAt(Entry);
    if (!Sym || Resolved)
      return std::nullopt;
    Resolved = Sym;
  }
  return Resolved ? std::optional<FunctionSym>(*Resolved) : std::nullopt;
}

std::optional<VariableSym>
DWARFDebugContext::resolveVariable(va_t FuncAddr, int64_t Offset) const {
  if (!PImpl || !PImpl->Loaded)
    return std::nullopt;
  VariableExtentLookup Result = PImpl->lookupLocal(FuncAddr, FuncAddr, Offset,
                                                   Impl::StackCoordinate::CFA);
  return Result.Status == VariableExtentLookupStatus::Unique
             ? std::optional<VariableSym>(std::move(Result.Variable))
             : std::nullopt;
}

void DWARFDebugContext::forEachVariableName(
    va_t FuncAddr, llvm::function_ref<void(llvm::StringRef)> Visit) const {
  if (!PImpl || !PImpl->Loaded)
    return;
  const auto Function = PImpl->Functions.find(FuncAddr);
  if (Function == PImpl->Functions.end())
    return;
  // Another worker's queries may drop them from the ones kept meanwhile.
  const Impl::FunctionLocals Locals =
      PImpl->localsFor(FuncAddr, Function->second);
  for (const auto &Local : *Locals)
    Visit(Local.Variable.Name);
  PImpl->frameOf(FuncAddr, Function->second)->forEachName(Visit);
}

VariableExtentLookup
DWARFDebugContext::resolveVariableAt(va_t FuncAddr, va_t UsePC,
                                     int64_t Offset) const {
  if (!PImpl || !PImpl->Loaded)
    return VariableExtentLookup::notFound();
  return PImpl->lookupLocal(FuncAddr, UsePC, Offset,
                            Impl::StackCoordinate::CFA);
}

std::optional<VariableSym>
DWARFDebugContext::resolveStackPointerVariable(va_t FuncAddr,
                                               int64_t Offset) const {
  if (!PImpl || !PImpl->Loaded)
    return std::nullopt;
  VariableExtentLookup Result = PImpl->lookupLocal(
      FuncAddr, FuncAddr, Offset, Impl::StackCoordinate::StackPointer);
  return Result.Status == VariableExtentLookupStatus::Unique
             ? std::optional<VariableSym>(std::move(Result.Variable))
             : std::nullopt;
}

std::optional<VariableSym>
DWARFDebugContext::resolveFrameVariable(va_t Entry, int64_t Offset) const {
  if (!PImpl || !PImpl->Loaded || PImpl->SubprogramExtents.isAmbiguous(Entry))
    return std::nullopt;
  const auto Function = PImpl->Functions.find(Entry);
  if (Function == PImpl->Functions.end())
    return std::nullopt;
  return PImpl->frameOf(Entry, Function->second)->at(Offset);
}

VariableExtentLookup
DWARFDebugContext::resolveStackPointerVariableAt(va_t FuncAddr, va_t UsePC,
                                                 int64_t Offset) const {
  if (!PImpl || !PImpl->Loaded)
    return VariableExtentLookup::notFound();
  return PImpl->lookupLocal(FuncAddr, UsePC, Offset,
                            Impl::StackCoordinate::StackPointer);
}

VariableExtentLookup
DWARFDebugContext::resolveFramePointerVariableAt(va_t FuncAddr, va_t UsePC,
                                                 int64_t Offset) const {
  if (!PImpl || !PImpl->Loaded)
    return VariableExtentLookup::notFound();
  return PImpl->lookupLocal(FuncAddr, UsePC, Offset,
                            Impl::StackCoordinate::FramePointer);
}

VariableExtentLookup
DWARFDebugContext::resolveRegisterVariableAt(va_t FuncAddr, va_t UsePC,
                                             uint64_t Register) const {
  if (!PImpl || !PImpl->Loaded ||
      Register > uint64_t(std::numeric_limits<int64_t>::max()))
    return VariableExtentLookup::notFound();
  return PImpl->lookupLocal(FuncAddr, UsePC, int64_t(Register),
                            Impl::StackCoordinate::Register);
}

std::optional<TypeSym> DWARFDebugContext::resolveType(uint64_t) const {
  return std::nullopt;
}

std::optional<SourceLoc> DWARFDebugContext::sourceLocation(va_t Addr) const {
  if (!PImpl || !PImpl->Loaded || !PImpl->DwarfCtx)
    return std::nullopt;

  PImpl->needLines();
  std::lock_guard<std::mutex> Guard(PImpl->ContextMutex);
  auto Info = PImpl->DwarfCtx->getLineInfoForAddress(
      {Addr, llvm::object::SectionedAddress::UndefSection});
  // LLVM names the file of an address without a row in the line table so.
  if (!Info || Info->FileName == llvm::DILineInfo::BadString ||
      (Info->FileName.empty() && Info->Line == 0))
    return std::nullopt;

  SourceLoc Loc;
  Loc.File = Info->FileName;
  Loc.Line = Info->Line;
  Loc.Col = Info->Column;
  return Loc;
}

llvm::Error DWARFDebugContext::withDWARFContext(
    llvm::function_ref<llvm::Error(llvm::DWARFContext &)> Use) const {
  if (!PImpl || !PImpl->Loaded || !PImpl->DwarfCtx)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "no DWARF was read");
  PImpl->needLines();
  PImpl->needLocations();
  std::lock_guard<std::mutex> Guard(PImpl->ContextMutex);
  // A whole-unit walk populates every lazy DIE cache. Its consumer keeps
  // owned facts, so release that reader when the walk ends rather than
  // retaining the full debug graph beside the imported type library. The
  // line and local-variable query readers keep their independent caches.
  auto Reader = openDWARF(*PImpl->Object);
  return Use(*Reader);
}

std::vector<FunctionSym> DWARFDebugContext::allFunctions() const {
  if (!PImpl || !PImpl->Loaded)
    return {};
  return PImpl->FuncList;
}

std::vector<DataObjectSym> DWARFDebugContext::allDataObjects() const {
  if (!PImpl || !PImpl->Loaded)
    return {};
  return PImpl->DataObjects;
}

std::optional<DataObjectSym>
DWARFDebugContext::resolveDataObject(va_t Addr) const {
  if (!PImpl || !PImpl->Loaded)
    return std::nullopt;
  const std::vector<DataObjectSym> &Objects = PImpl->DataObjects;
  const std::vector<size_t> &Order = PImpl->DataObjectByAddress;
  const auto Begin = std::lower_bound(
      Order.begin(), Order.end(), Addr,
      [&](size_t Index, va_t Value) { return Objects[Index].Addr < Value; });
  const auto End =
      std::upper_bound(Begin, Order.end(), Addr, [&](va_t Value, size_t Index) {
        return Value < Objects[Index].Addr;
      });
  for (auto Index = Begin; Index != End; ++Index)
    if (!Objects[*Index].Name.empty())
      return Objects[*Index];
  return std::nullopt;
}

std::pair<std::optional<va_t>, std::optional<va_t>>
DWARFDebugContext::dataSymbolsAround(va_t Addr) const {
  if (!PImpl || !PImpl->Loaded)
    return {};
  const std::vector<DataObjectSym> &Objects = PImpl->DataObjects;
  const std::vector<size_t> &Order = PImpl->DataObjectByAddress;
  const auto After = std::upper_bound(
      Order.begin(), Order.end(), Addr,
      [&](va_t Value, size_t Index) { return Value < Objects[Index].Addr; });
  std::optional<va_t> BeforeAddr;
  std::optional<va_t> AfterAddr;
  if (After != Order.begin())
    BeforeAddr = Objects[*std::prev(After)].Addr;
  if (After != Order.end())
    AfterAddr = Objects[*After].Addr;
  return {BeforeAddr, AfterAddr};
}

bool DWARFDebugContext::hasAuthenticatedFunctionSignatures() const {
  // Function declarations and object extents share the same exact-image / dSYM
  // UUID authentication gate.  Their semantic capabilities stay separate at
  // the DebugContext boundary so a future names-only or types-only provider
  // cannot accidentally borrow the other one.
  return PImpl && PImpl->Loaded && PImpl->AuthenticatedObjectExtents;
}

AuthenticatedReturnValueState
DWARFDebugContext::resolveAuthenticatedReturnValueState(va_t Entry) const {
  if (!PImpl || !PImpl->Loaded || !PImpl->AuthenticatedObjectExtents ||
      PImpl->SubprogramExtents.isAmbiguous(Entry))
    return {};
  const auto It = PImpl->ReturnValueStates.find(Entry);
  return It == PImpl->ReturnValueStates.end() ? AuthenticatedReturnValueState{}
                                              : It->second;
}

bool DWARFDebugContext::hasAuthenticatedObjectExtents() const {
  return PImpl && PImpl->Loaded && PImpl->AuthenticatedObjectExtents;
}

std::vector<AuthenticatedRecordParameter>
DWARFDebugContext::Impl::recordParameters(llvm::DWARFDie Die,
                                          va_t Entry) const {
  std::vector<AuthenticatedRecordParameter> Records;
  const bool Go = ofGoUnit(Die);
  for (const llvm::DWARFDie Child : listedParameters(Die))
    if (Child.getTag() == llvm::dwarf::DW_TAG_formal_parameter &&
        !(Go && goResult(Child)))
      if (auto Record = recordParameter(Child, Entry))
        Records.push_back(std::move(*Record));
  return Records;
}

std::vector<AuthenticatedRecordParameter>
DWARFDebugContext::resolveAuthenticatedRecordParameters(va_t Entry) const {
  if (!PImpl || !PImpl->Loaded || !PImpl->AuthenticatedObjectExtents ||
      PImpl->SubprogramExtents.isAmbiguous(Entry))
    return {};
  const auto Function = PImpl->Functions.find(Entry);
  if (Function == PImpl->Functions.end() || !Function->second.HasLocalDie)
    return {};
  std::vector<AuthenticatedRecordParameter> Records;
  PImpl->Readers->withDIE(Function->second.LocalDieOffset,
                          [&](llvm::DWARFDie Die) {
                            if (Die.isValid())
                              Records = PImpl->recordParameters(Die, Entry);
                          });
  std::set<uint64_t> Registers;
  for (const auto &Parameter : Records)
    if (!Registers.insert(Parameter.Register).second)
      return {};
  return Records;
}

std::optional<GoMixedResultLayout>
DWARFDebugContext::resolveGoMixedResultLayout(va_t Entry) const {
  if (!hasAuthenticatedFunctionSignatures() ||
      PImpl->MachineArch != llvm::Triple::x86_64 || !PImpl->Object->isELF() ||
      PImpl->SubprogramExtents.isAmbiguous(Entry))
    return std::nullopt;
  const auto Function = PImpl->Functions.find(Entry);
  if (Function == PImpl->Functions.end() || !Function->second.HasLocalDie)
    return std::nullopt;
  std::lock_guard<std::mutex> Guard(PImpl->ContextMutex);
  const auto [It, Inserted] = PImpl->GoMixedResults.try_emplace(Entry);
  if (Inserted)
    PImpl->Readers->withDIE(Function->second.LocalDieOffset,
                            [&](llvm::DWARFDie Die) {
                              It->second = PImpl->goMixedResultLayout(Die);
                            });
  return It->second;
}

std::optional<GoRegisterResults>
DWARFDebugContext::resolveGoRegisterResults(va_t Entry) const {
  if (!hasAuthenticatedFunctionSignatures() ||
      PImpl->MachineArch != llvm::Triple::x86_64 || !PImpl->Object->isELF() ||
      PImpl->SubprogramExtents.isAmbiguous(Entry))
    return std::nullopt;
  const auto Function = PImpl->Functions.find(Entry);
  if (Function == PImpl->Functions.end() || !Function->second.HasLocalDie)
    return std::nullopt;
  std::lock_guard<std::mutex> Guard(PImpl->ContextMutex);
  const auto [It, Inserted] = PImpl->GoRegisterResultsAt.try_emplace(Entry);
  if (Inserted)
    PImpl->Readers->withDIE(Function->second.LocalDieOffset,
                            [&](llvm::DWARFDie Die) {
                              It->second = PImpl->goRegisterResults(Die);
                            });
  return It->second;
}

bool DWARFDebugContext::hasInfo() const { return PImpl && PImpl->Loaded; }

} // namespace neverd

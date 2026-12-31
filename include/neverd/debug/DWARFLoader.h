//===- DWARFLoader.h - DWARF debug info loader --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares DWARFDebugContext which loads DWARF debug information from
/// ELF and Mach-O binaries via LLVM's DWARFContext.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_DWARFLOADER_H
#define NEVERD_DEBUG_DWARFLOADER_H

#include "neverd/debug/DebugContext.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/Error.h"
#include "llvm/TargetParser/Triple.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

namespace llvm {
class DWARFContext;
namespace object {
class ObjectFile;
} // namespace object
} // namespace llvm

namespace neverd {

struct BinaryImage;

enum class DWARFLoadTrust {
  InImage,
  UnauthenticatedCompanion,
};

namespace dwarf_loader_detail {

using SubprogramRange = std::pair<va_t, va_t>;

/// Closed set of location-expression shapes that the exact-object resolver
/// understands.  Malformed also covers otherwise valid DWARF expressions
/// whose complete semantics are outside this resolver's deliberately narrow
/// stack-coordinate and whole-register model.
enum class LocationExpressionBase {
  CFA,
  StackPointer,
  FramePointer,
  FrameBase,
  Register,
  NonStack,
  Malformed,
};

struct DecodedLocationExpression {
  LocationExpressionBase Base = LocationExpressionBase::Malformed;
  int64_t Offset = 0;
};

/// Pure merge policy used while following DW_AT_specification and
/// DW_AT_abstract_origin.  Unspecified means the current DIE contributed no
/// declaration; NoValue is a followed declaration that omits DW_AT_type.
enum class ReturnTypeProvenanceStatus : uint8_t {
  Unspecified,
  NoValue,
  Value,
  Malformed,
};

ReturnTypeProvenanceStatus
mergeReturnTypeProvenance(ReturnTypeProvenanceStatus Current,
                          ReturnTypeProvenanceStatus Candidate,
                          bool SameConcreteType = true);

DecodedLocationExpression decodeLocationExpressionShape(
    uint8_t Opcode, std::span<const uint64_t> Operands, bool Complete,
    bool IsFrameBase, std::optional<unsigned> StackPointerRegister,
    std::optional<unsigned> FramePointerRegister);

/// Order-independent ambiguity index for subprogram DIE extents.  Duplicate
/// or overlapping DIEs may still contribute names and lines, but can never let
/// whichever compile unit happened to be visited last publish object bounds.
class SubprogramExtentRegistry {
public:
  void insert(va_t Entry, std::span<const SubprogramRange> Ranges);
  void append(SubprogramExtentRegistry &&Other);
  /// Finish once after ingest, before publishing the context to readers.
  void finalize() const;
  bool isAmbiguous(va_t Entry) const;

private:
  struct Record {
    va_t Entry = InvalidVA;
    std::vector<SubprogramRange> Ranges;
    bool Ambiguous = false;
  };
  std::vector<Record> Records;
  mutable bool Dirty = false;
  mutable std::unordered_set<va_t> AmbiguousEntries;
};

} // namespace dwarf_loader_detail

/// The DWARF file inside the .dSYM bundle beside the Mach-O image at
/// \p BinaryPath: <image>.dSYM, or a bundle named after the image's stem.
/// Empty when there is none or the directory cannot be read.
std::filesystem::path findDSYMFile(const std::filesystem::path &BinaryPath);

/// The DWARF file inside the .dSYM bundle \p Bundle,
/// Contents/Resources/DWARF/<file>.  Empty when it holds none.
std::filesystem::path dSYMBundleFile(const std::filesystem::path &Bundle);

/// Whether the object file at \p Path holds DWARF compile units, the test
/// DWARFDebugContext::load applies to an image and to its .dSYM file.
bool hasDWARFUnits(const std::filesystem::path &Path);
/// The same check for an ELF payload already selected by a loader.
bool hasELFDWARFUnits(std::span<const uint8_t> Bytes);

/// Whether \p Obj has a section the DWARF reader takes units from. A reader
/// keeps every section and looks up every name: an object without such a
/// section, as most programs are shipped, needs none to say that it holds no
/// unit.
bool hasDWARFUnitSection(const llvm::object::ObjectFile &Obj);

class DWARFDebugContext : public DebugContext {
public:
  ~DWARFDebugContext() override;

  /// Subset of the sorted entries with an unambiguous, signature-bearing
  /// C definition matching a stated function in the same linked image.
  /// An exact constant-propagation copy can inherit absence of a result
  /// from its abstract prototype, never the original parameter list.
  static std::vector<va_t>
  embeddedVoidDefinitions(const BinaryImage &Image,
                          std::span<const va_t> Entries);

  /// Matching definitions returning an integer of the specified byte width.
  /// A specialized copy supplies demand only. Include it only for a selected
  /// body whose result carriers will be checked on every return path.
  static std::vector<va_t>
  embeddedIntegerDefinitions(const BinaryImage &Image,
                             std::span<const va_t> Entries, uint16_t Bytes,
                             bool IncludeConstantCopies = false);

  /// As above, but require an explicit C (void) parameter list. This
  /// does not classify a hidden result pointer or any other ABI carrier.
  static std::vector<va_t>
  embeddedParameterlessDefinitions(const BinaryImage &Image,
                                   std::span<const va_t> Entries);

  /// Proved i386 register forwarding, keyed by return PC. A visitor
  /// takes a saved cursor and a context, not the full bank.
  struct I386RegisterForward {
    va_t Caller;
    uint64_t TargetRegister;
    bool ReturnsPair = false;
    // A visitor reloads the target and data from the same record
    // (RecordRegister != 0) or from distinct CFA-relative spill slots.
    uint8_t CursorRegister = 0;
    int8_t TargetOffset = 0;
    int8_t ContextOffset = 0;
    uint8_t RecordRegister = 0;
    // If present, the table contains visit(item) and next(item).
    // Both accept just the cursor, rather than a separate context.
    std::optional<int8_t> NextMethodOffset = std::nullopt;
    // A byte-output member takes a receiver, an index and this many
    // output pointers. Only a proved status method returns a word.
    uint8_t Outputs : 7 = 0;
    uint8_t ReturnsStatus : 1 = 0;
  };
  /// For a same-origin inline dispatch: caller, scope, return PC, target
  /// register, and the receiver/low/high carriers at the start of the scope.
  /// A proved path names two data members, not a static callee.
  using I386MethodLookup =
      llvm::function_ref<std::optional<std::array<uint32_t, 2>>(
          va_t, va_t, va_t, uint64_t, const std::array<uint64_t, 3> &)>;

  /// The two loads and live arguments of a possible local-output call.
  /// Zero SavedRegister means a direct receiver reload from HomeCFA.
  struct I386OutputCall {
    uint32_t Table, Member;
    int32_t HomeCFA, FirstCFA, Bias;
    uint64_t SavedRegister, IndexRegister;
    uint8_t Count;
    // A receiver retained in a nonvolatile register may be accompanied
    // by separate homes for the index and the address of the output.
    struct Spills {
      int32_t IndexCFA, OutputCFA;
    };
    std::optional<Spills> Reload;
  };
  using I386OutputLookup = llvm::function_ref<std::optional<I386OutputCall>(
      va_t Caller, va_t PC, uint64_t Target)>;

  /// Widths of fixed C parameters whose physical locations prove the
  /// i386 regparm(3) prefix and consecutive CFA-relative stack suffix.
  /// Widths above eight bytes denote whole-word stack records. A partial
  /// record location needs matching member, call-site and CFA evidence;
  /// neither its size nor a later spill establishes the incoming layout.
  /// As above, require sorted linked entries and no hidden result.
  static std::map<va_t, std::vector<uint16_t>> embeddedI386RegparmParameters(
      const BinaryImage &Image, std::span<const va_t> Entries,
      std::map<va_t, I386RegisterForward> *Forwards = nullptr,
      I386MethodLookup Lookup = nullptr, I386OutputLookup Outputs = nullptr);

  /// Pointer positions in fixed C signatures with one integer carrier per
  /// parameter and no hidden result. Entries must be sorted as above.
  static std::map<va_t, std::vector<bool>>
  embeddedWordPointerParameters(const BinaryImage &Image,
                                std::span<const va_t> Entries);

  /// One linked x86 word load whose value feeds a single-bit test.
  /// The register is the source architecture's physical address register.
  struct WordBitRead {
    va_t Entry;
    va_t PC;
    uint16_t Size;
    uint64_t Base;
    int64_t Displacement;
    unsigned Bit;
  };

  /// Indices for which an embedded C inline signature and both concrete
  /// parameter locations describe this bit of this volatile word.
  static std::vector<size_t>
  embeddedVolatileBitReads(const BinaryImage &Image,
                           std::span<const WordBitRead> Reads);

  /// \p RequiredArch picks the slice of a universal file, a .dSYM's among
  /// them, and refuses an object of another architecture.
  static std::unique_ptr<DWARFDebugContext>
  load(const std::filesystem::path &BinaryPath, BinaryFormat Fmt,
       DWARFLoadTrust Trust, std::span<const uint8_t> ExpectedImageBytes = {},
       std::optional<llvm::Triple::ArchType> RequiredArch = std::nullopt);

  /// Read from \p Image, whose code the context describes, where the stack and
  /// frame pointers of the functions stand, which their variables' places may
  /// count from.  Call it before anyone asks for one.
  void readFrameRegisters(const BinaryImage &Image);

  /// Resolve an image's own DWARF, including a checked Linux ELF payload.
  static std::unique_ptr<DWARFDebugContext>
  loadImage(const std::filesystem::path &BinaryPath, const BinaryImage &Image);

  std::optional<FunctionSym> resolveFunction(va_t Addr) const override;
  std::optional<VariableSym> resolveVariable(va_t FuncAddr,
                                             int64_t Offset) const override;
  void forEachVariableName(
      va_t FuncAddr,
      llvm::function_ref<void(llvm::StringRef)> Visit) const override;
  VariableExtentLookup resolveVariableAt(va_t FuncAddr, va_t UsePC,
                                         int64_t Offset) const override;
  std::optional<VariableSym>
  resolveStackPointerVariable(va_t FuncAddr, int64_t Offset) const override;
  VariableExtentLookup
  resolveStackPointerVariableAt(va_t FuncAddr, va_t UsePC,
                                int64_t Offset) const override;
  std::optional<VariableSym>
  resolveFrameVariable(va_t Entry, int64_t Offset) const override;
  VariableExtentLookup
  resolveFramePointerVariableAt(va_t FuncAddr, va_t UsePC,
                                int64_t Offset) const override;
  VariableExtentLookup
  resolveRegisterVariableAt(va_t FuncAddr, va_t UsePC,
                            uint64_t Register) const override;
  std::optional<TypeSym> resolveType(uint64_t TypeId) const override;
  std::optional<SourceLoc> sourceLocation(va_t Addr) const override;
  std::vector<FunctionSym> allFunctions() const override;
  std::vector<DataObjectSym> allDataObjects() const override;
  std::optional<DataObjectSym> resolveDataObject(va_t Addr) const override;
  std::pair<std::optional<va_t>, std::optional<va_t>>
  dataSymbolsAround(va_t Addr) const override;
  bool hasAuthenticatedFunctionSignatures() const override;
  AuthenticatedReturnValueState
  resolveAuthenticatedReturnValueState(va_t Entry) const override;
  bool hasAuthenticatedObjectExtents() const override;
  std::vector<AuthenticatedRecordParameter>
  resolveAuthenticatedRecordParameters(va_t Entry) const override;
  std::optional<GoMixedResultLayout>
  resolveGoMixedResultLayout(va_t Entry) const override;
  std::optional<GoRegisterResults>
  resolveGoRegisterResults(va_t Entry) const override;
  bool hasInfo() const override;

  /// Runs \p Use on the DWARF this context read, for a reader that walks
  /// its units whole, such as the local type import; no other query reads
  /// it meanwhile. The reader and its DIEs live only during Use: consumers
  /// must return owned facts, not LLVM references. An error when the context
  /// read none.
  llvm::Error withDWARFContext(
      llvm::function_ref<llvm::Error(llvm::DWARFContext &)> Use) const;

private:
  DWARFDebugContext() = default;
  static std::unique_ptr<DWARFDebugContext>
  loadImpl(const std::filesystem::path &BinaryPath, BinaryFormat Fmt,
           DWARFLoadTrust Trust, std::span<const uint8_t> ExpectedImageBytes,
           std::optional<llvm::Triple::ArchType> RequiredArch,
           const BinaryImage *LinuxImage);

  struct Impl;
  std::unique_ptr<Impl> PImpl;
};

} // namespace neverd

#endif // NEVERD_DEBUG_DWARFLOADER_H

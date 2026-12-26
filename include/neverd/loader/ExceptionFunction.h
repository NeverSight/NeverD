//===- ExceptionFunction.h - Per-function exception record ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// One normalized runtime-function record: the code it covers, the native
/// table it came from, the unwind actions it declares, and whichever of the
/// language models decoded alongside it.  A record carries several language
/// readings at once where the models genuinely overlap, because a Rust or
/// Objective-C frame annotates a table it shares rather than replacing it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_EXCEPTIONFUNCTION_H
#define NEVERD_LOADER_EXCEPTIONFUNCTION_H

#include "neverd/loader/ARM/LanguageEHARM.h"
#include "neverd/loader/ExceptionCommon.h"
#include "neverd/loader/ExceptionEncoding.h"
#include "neverd/loader/ExceptionModel.h"
#include "neverd/loader/ExceptionPersonality.h"
#include "neverd/loader/ExceptionUnwindOp.h"
#include "neverd/loader/ExceptionWindowsEH.h"
#include "neverd/loader/LanguageEHCompact.h"
#include "neverd/loader/LanguageEHDelphi.h"
#include "neverd/loader/LanguageEHDwarf.h"
#include "neverd/loader/LanguageEHGo.h"
#include "neverd/loader/LanguageEHItanium.h"
#include "neverd/loader/LanguageEHObjC.h"
#include "neverd/loader/LanguageEHRegistration.h"
#include "neverd/loader/LanguageEHRust.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

/// Keep the common unwind record small. Allocate language tables and
/// independent decode history only for frames that carry them. A copied
/// frame must still own independent, mutable records.
template <typename T> class ExceptionPayload {
public:
  ExceptionPayload() = default;
  ExceptionPayload(const T &Value) : Data(std::make_unique<T>(Value)) {}
  ExceptionPayload(T &&Value) : Data(std::make_unique<T>(std::move(Value))) {}
  ExceptionPayload(const ExceptionPayload &Other)
      : Data(Other ? std::make_unique<T>(*Other) : nullptr) {}
  ExceptionPayload &operator=(const ExceptionPayload &Other) {
    if (this != &Other)
      *this = ExceptionPayload(Other);
    return *this;
  }
  ExceptionPayload(ExceptionPayload &&) noexcept = default;
  ExceptionPayload &operator=(ExceptionPayload &&) noexcept = default;

  explicit operator bool() const { return has_value(); }
  bool has_value() const { return Data != nullptr; }
  const T *operator->() const { return Data.get(); }
  T *operator->() { return Data.get(); }
  const T &operator*() const { return *Data; }
  T &operator*() { return *Data; }
  void reset() { Data.reset(); }
  template <typename... Args> T &emplace(Args &&...Values) {
    Data = std::make_unique<T>(std::forward<Args>(Values)...);
    return *Data;
  }

private:
  std::unique_ptr<T> Data;
};

struct ExceptionFunction {
  ExceptionAddressRange CodeRange;
  /// The function's first instruction, when it comes before \ref CodeRange:
  /// the call landing pad bionic's AArch64 assembly puts ahead of the frame.
  /// Zero when the function begins where its frame does.
  va_t FunctionEntry = 0;
  RuntimeFunctionKind Kind = RuntimeFunctionKind::Primary;
  ExceptionEncoding Encoding = ExceptionEncoding::Unknown;
  ExceptionParseStatus ParseStatus = ExceptionParseStatus::Complete;

  /// Native table provenance.  RVAs are retained for diagnostics and patch
  /// replacement; addresses are normalized image VAs for IR consumers.
  uint32_t RuntimeFunctionRVA = 0;
  uint32_t UnwindInfoRVA = 0;
  va_t UnwindInfoVA = 0;
  uint8_t UnwindVersion = 0;
  uint8_t UnwindFlags = 0;
  uint32_t PrologueSize = 0;
  uint16_t FrameRegister = 0;
  uint32_t FrameOffset = 0;
  uint32_t PackedUnwindData = 0;
  std::vector<uint8_t> NativeUnwindBytes;
  std::vector<UnwindOperation> UnwindOperations;
  std::vector<UnwindEpilog> Epilogs;

  va_t PersonalityVA = 0;
  va_t HandlerDataVA = 0;
  ExceptionPersonality Personality = ExceptionPersonality::None;
  std::string PersonalityName;
  ExceptionPayload<SEHExceptionInfo> SEH;
  ExceptionPayload<CxxExceptionInfo> Cxx;
  ExceptionPayload<GSCookieInfo> GSCookie;

  /// Itanium model: the DWARF frame description and its LSDA.
  ExceptionPayload<DwarfFDE> Dwarf;
  ExceptionPayload<ItaniumEHInfo> Itanium;
  /// ARM EHABI model: the index entry and the `.ARM.extab` entry it reached.
  /// Present beside \ref Itanium rather than instead of it, because a C++
  /// frame on this target keeps its language data inside the EHABI entry --
  /// the two describe one frame and neither is readable without the other.
  ExceptionPayload<ARMEHABIInfo> ARMEHABI;
  /// Darwin compact-unwind entry covering this range.
  ExceptionPayload<CompactUnwindEntry> Compact;
  /// x86-32 registration model: the chain the prologue installed.
  ExceptionPayload<RegistrationChainInfo> Registration;
  /// Delphi x86-32 model: the `TExcFrame` the prologue linked, present instead
  /// of \ref Registration because such a frame has no scope table to fill it.
  ExceptionPayload<DelphiFrameInfo> Delphi;
  /// Delphi x86-64 model: the `TExcData` scope array in the handler data.
  /// Delphi dropped the registration chain on this target, so a frame carries
  /// one of these or a \ref Delphi record but never both.
  ExceptionPayload<DelphiScopeTable> DelphiScopes;
  /// Go model: the runtime's frame metadata for this function.
  ExceptionPayload<GoFunctionEH> Go;
  /// Rust reading of whichever table model this record already carries.  Rust
  /// shares the Itanium LSDA with C++ and the MSVC `FuncInfo` with Windows
  /// C++, so this does not replace either -- it says what the shared structure
  /// means for a Rust frame.
  ExceptionPayload<RustFunctionEH> Rust;
  /// Objective-C reading of whichever table model this record already carries.
  /// Like \ref Rust this annotates a shared structure rather than replacing
  /// it: Objective-C borrows the Itanium LSDA and, on `*-windows-msvc`, the
  /// MSVC `FuncInfo`, and what differs is how the type table is read and what
  /// a pad's runtime calls say it is for.
  ExceptionPayload<ObjCFunctionEH> ObjC;

  /// Index of the primary record for a chained/fragment record, when known.
  std::optional<size_t> PrimaryFunctionIndex;
  std::optional<ExceptionAddressRange> ChainedPrimaryRange;
  uint32_t ChainedUnwindInfoRVA = 0;
  std::vector<std::string> Diagnostics;

  /// Replaceable structural and language contributions to the compatibility
  /// parse summary below.  Appended after the original data fields so existing
  /// positional aggregate initializers retain their field mapping.  Records
  /// produced by older decoders may leave this empty; their existing status
  /// and diagnostics then remain authoritative.
  ExceptionPayload<ExceptionFunctionDecodeProvenance> DecodeProvenance;

  /// Set once language personalities and handler tables have been resolved
  /// for this record, so a later `--func` request can decode another entry
  /// without re-walking already finished frames.
  bool LanguageTablesResolved = false;

  /// Disjoint code chunks governed by this function, in address order.
  /// These are chained cold records for table-driven EH, or table-owned
  /// callbacks for x86 registration EH. Intervening functions and cleanup
  /// relays retain their own calling contracts.
  std::vector<ExceptionAddressRange> FragmentRanges;

  ExceptionModel model() const { return getExceptionEncodingModel(Encoding); }

  /// The part of this function's code that holds \p Range: \ref CodeRange or
  /// one of \ref FragmentRanges.
  std::optional<ExceptionAddressRange>
  codeChunkContaining(const ExceptionAddressRange &Range) const {
    if (CodeRange.contains(Range))
      return CodeRange;
    for (const ExceptionAddressRange &Fragment : FragmentRanges)
      if (Fragment.contains(Range))
        return Fragment;
    return std::nullopt;
  }

  /// True when \p Range lies in one part of this function's code.
  bool ownsCode(const ExceptionAddressRange &Range) const {
    return codeChunkContaining(Range).has_value();
  }

  /// Where the function's body ends: after \ref CodeRange and the fragments
  /// that follow it without a gap.  MSVC splits a function's pdata wherever
  /// its unwind state changes and only the first record names the function,
  /// so a disassembler shows those records as one body; a fragment past a
  /// gap stays an outlying chunk.
  va_t contiguousEnd() const {
    va_t End = CodeRange.End;
    for (const ExceptionAddressRange &Fragment : FragmentRanges)
      if (Fragment.Begin == End)
        End = Fragment.End;
    return End;
  }

  /// True when \p Address is in this function's code.
  bool ownsCode(va_t Address) const {
    return Address != InvalidVA &&
           ownsCode(ExceptionAddressRange{Address, Address + 1});
  }

  /// Start tracking independently replaceable parse contributions.
  ///
  /// Existing compatibility state becomes the structural baseline so opting
  /// an older record into provenance cannot silently improve or erase it.
  ExceptionFunctionDecodeProvenance &establishDecodeProvenance() {
    if (!DecodeProvenance) {
      DecodeProvenance.emplace();
      DecodeProvenance->Structural.ParseStatus = ParseStatus;
      DecodeProvenance->Structural.Diagnostics = Diagnostics;
    }
    return *DecodeProvenance;
  }

  /// Rebuild the legacy summary fields in a stable, source-defined order.
  void rebuildParseSummary() {
    if (!DecodeProvenance)
      return;
    ParseStatus =
        mergeExceptionParseStatus(DecodeProvenance->Structural.ParseStatus,
                                  DecodeProvenance->Language.ParseStatus);
    Diagnostics = DecodeProvenance->Structural.Diagnostics;
    Diagnostics.insert(Diagnostics.end(),
                       DecodeProvenance->Language.Diagnostics.begin(),
                       DecodeProvenance->Language.Diagnostics.end());
  }

  /// True when this record carries decoded language or frame-security data.
  bool hasLanguageTable() const {
    return SEH.has_value() || Cxx.has_value() || Itanium.has_value() ||
           Registration.has_value() || Delphi.has_value() ||
           DelphiScopes.has_value() || Go.has_value() || GSCookie.has_value();
  }

  /// True when this record only says how to unwind the frame: it is fully
  /// parsed and names no personality routine, handler data or language table,
  /// so no handler or cleanup of this function runs during an unwind.
  /// Ordinary Objective-C runtime calls do not install a local unwind handler.
  bool describesUnwindOnly() const {
    return ParseStatus == ExceptionParseStatus::Complete &&
           !hasLanguageTable() && !Rust &&
           (!ObjC || (ObjC->LandingPads.empty() && !ObjC->UsesFragileSetjmp &&
                      !ObjC->UsesMSVCTables)) &&
           Personality == ExceptionPersonality::None && PersonalityVA == 0 &&
           PersonalityName.empty() && HandlerDataVA == 0 &&
           (!Dwarf || Dwarf->LSDAVA == 0);
  }

  bool canRegenerateLanguageMetadata() const {
    // Native regeneration is currently a Windows-table capability.  Every
    // other model is decoded and structured but must not authorize a rewrite
    // that would have to reproduce a contract NeverD cannot yet emit.
    if (model() != ExceptionModel::WindowsTable)
      return false;
    if (SEH)
      for (const SEHScopeRecord &Scope : SEH->Scopes)
        if (Scope.NormalizedFilterVA != 0)
          return false;
    return ParseStatus == ExceptionParseStatus::Complete &&
           !hasGSCookiePersonality(Personality) &&
           Personality != ExceptionPersonality::CxxFrameHandler4 &&
           Encoding != ExceptionEncoding::X64UnwindV3;
  }
};

/// The instruction-domain range of \p Scope when it lies in one part of
/// \p Owner's code, normalized against that part.  It ends where the code the
/// runtime guards does (SEHScopeRecord::GuardedCodeEnd).
inline std::optional<ExceptionAddressRange>
getSemanticSEHGuardedRange(const SEHScopeRecord &Scope, Arch TargetArch,
                           const ExceptionFunction &Owner) {
  const std::optional<ExceptionAddressRange> Chunk =
      Owner.codeChunkContaining(Scope.GuardedRange);
  if (!Chunk)
    return std::nullopt;
  std::optional<ExceptionAddressRange> Range =
      getSemanticSEHGuardedRange(Scope, TargetArch, *Chunk);
  if (Range && Scope.GuardedCodeEnd)
    Range->End = std::min(Range->End, Scope.GuardedCodeEnd);
  return Range;
}

} // namespace neverd

#endif // NEVERD_LOADER_EXCEPTIONFUNCTION_H

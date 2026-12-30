//===- SessionMsvcSource.cpp - Selected MSVC exception bodies -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Gather the funclets and throw callbacks needed by both C views of a
/// selected function. Analyze missing callbacks within the session's image.
///
//===----------------------------------------------------------------------===//

#include "SessionImpl.h"

#include "neverd/Common.h"
#include "neverd/ir/med/MedMsvcThrowInfo.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/RTTI.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/SaveAndRestore.h"

#include <set>
#include <vector>

namespace neverd::sdk {

bool Session::prepareMsvcSourceBodies(va_t Entry, PipelineDepth Depth,
                                      std::set<va_t> &Bodies) {
  const bool ImageRelativeThrowInfo =
      coff_loader::msvcSourceCxxTarget(Img.Arch, Img.Format);
  if (!ImageRelativeThrowInfo) {
    const MedFunc *Root = findMedFunc(Entry);
    if (!Root || !Root->ExceptionMetadata || !Root->ExceptionMetadata->Cxx)
      return true;
  }
  // A throw's second argument becomes known in MedIR, after the initial
  // function detection. Analyze any newly named, in-image callbacks with the
  // original selection so their calls have the same recovered contracts.
  std::set<va_t> Roots = OnlyFunctionEntries;
  for (;;) {
    Bodies.clear();
    std::set<va_t> Missing;
    std::vector<va_t> Work = {Entry};
    Bodies.insert(Entry);
    for (size_t I = 0; I < Work.size(); ++I) {
      const auto Add = [&](va_t Address) {
        if (Address && Bodies.insert(Address).second)
          Work.push_back(Address);
      };
      // A linkable symbol represents the callback in another unit. An
      // unnamed callback must be code at the exact address the table gives.
      const auto AddCallback = [&](va_t Address) {
        if (!Address || !Img.statedFunctionNameAt(Address).empty() ||
            !Img.isFunctionEntryCandidateAt(Address))
          return;
        const ExceptionFunction *Owner =
            Img.ExceptionMetadata.findFunction(Address);
        if (Owner && Owner->CodeRange.Begin != Address)
          return;
        if (const LowFunc *Low = findLowFunc(Address)) {
          if (Low->hasCompleteLiftCoverage() &&
              Low->UnsafeIndirectBranchAddresses.empty())
            Add(Address);
        } else if (!Roots.count(Address))
          Missing.insert(Address);
      };
      const MedFunc *Func = findMedFunc(Work[I]);
      if (!Func)
        continue;
      if (const auto &EH = Func->ExceptionMetadata; EH && EH->Cxx) {
        for (const CxxUnwindAction &Action : EH->Cxx->UnwindMap) {
          if (Action.Kind == CxxUnwindAction::ActionKind::Direct)
            Add(Action.ActionVA);
          else if (ImageRelativeThrowInfo && Action.isDestructor() &&
                   EH->ParseStatus == ExceptionParseStatus::Complete &&
                   EH->Cxx->hasValidStateGraph())
            AddCallback(Action.ActionVA);
        }
        for (const CxxTryBlock &Try : EH->Cxx->TryBlocks)
          for (const CxxCatchHandler &Handler : Try.Handlers)
            Add(Handler.HandlerVA);
      }
      if (!ImageRelativeThrowInfo)
        continue;
      // An optimized Thumb parent can keep an input in R2 or R3 across
      // calls to a leaf with no pdata. A selected unit still needs that
      // leaf's LowIR for the ordinary register-preservation proof. Do not
      // add it to the emitted callbacks or recurse through its callees.
      const bool NeedLeaves =
          Img.Arch == Arch::ARM && !Roots.empty() && Func->ArmCxxLocalBytes &&
          !Func->CallClobbers.empty() && !UsingAnalystCallContracts;
      MsvcThrowInfoAddresses Throws(*Func, Img.getPointerSize());
      for (const MedCallInfo &Call : Func->CallInfos) {
        const va_t Target = Call.TargetAddr;
        if (NeedLeaves && !Call.IsIndirect && !Call.SourceCallHint && Target &&
            !(Target & 1) && !Roots.count(Target) && !findLowFunc(Target) &&
            !Img.findImportAt(Target) && !Img.isImportStubAt(Target) &&
            !Img.ExceptionMetadata.findFunction(Target) &&
            Img.instructionModeAt(Target) == InstructionMode::Thumb &&
            Img.isFunctionEntryCandidateAt(Target) &&
            !Img.functionHasBytePatch(Target))
          Missing.insert(Target);
        llvm::StringRef Name = Call.TargetName;
        Name.consume_front("__imp_");
        if (!isMsvcCxxThrowCallName(Name))
          continue;
        const Import *Import = Img.findImportAt(Call.TargetAddr);
        if (!isMsvcCxxThrowCallName(
                Import ? llvm::StringRef(Import->Name)
                       : Img.statedFunctionNameAt(Call.TargetAddr)))
          continue;
        const auto Address = Throws.address(Call);
        if (!Address)
          continue;
        if (auto Info = coff_loader::readMsvcThrowInfo(Img, *Address))
          for (va_t Callback : Info->callbacks())
            AddCallback(Callback);
      }
    }
    if (Missing.empty() || OnlyFunctionEntries.empty() ||
        UsingAnalystCallContracts)
      return true;
    Roots.insert(Missing.begin(), Missing.end());
    // These bodies belong to this source projection. Keep the user's
    // selection across navigation and later whole-image queries.
    llvm::SaveAndRestore Selection(OnlyFunctionEntries, Roots);
    clearPipelineResult();
    if (!ensurePipeline(Depth))
      return false;
  }
}

} // namespace neverd::sdk

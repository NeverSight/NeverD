//===- NeverDCAPIDecompile.cpp - C API: decompilation and IR
//---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Single-function decompilation, multi-stage IR dump (Low/Med/High/LLVM),
/// and high-level pipeline operations for lift and decompile-all.
///
//===----------------------------------------------------------------------===//

#include "../../backend/c/CIdentifier.h"
#include "FastView.h"
#include "FunctionAssembly.h"
#include "FunctionAuditReason.h"
#include "FunctionDeclaration.h"
#include "InstructionFlow.h"
#include "LLVMFunctionView.h"
#include "LibraryPresentation.h"
#include "PartialSource.h"
#include "ProcessorImage.h"
#include "SessionImpl.h"
#include "SourceDefinitionNotes.h"
#include "SourceEdits.h"
#include "X86/InlineAssemblyView.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/dialect/SourceDialect.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/evm/analysis/EVMAnalyzer.h"
#include "neverd/evm/emit/EVMCEmitter.h"
#include "neverd/evm/emit/EVMSolidityEmitter.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/high/HighIRPrint.h"
#include "neverd/ir/high/HighVariableEdits.h"
#include "neverd/ir/high/SEHFinallyBodies.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/ir/med/MedFrameRegions.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/loader/LanguageRuntime.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/sbf/analysis/SBFAnalyzer.h"
#include "neverd/sbf/emit/SBFCEmitter.h"
#include "neverd/sbf/emit/SBFRustEmitter.h"
#include "neverd/sdk/AssemblyView.h"
#include "neverd/sdk/Limits.h"
#include "neverd/support/StringScan.h"
#include "neverd/types/TypeRender.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/NativeFormatting.h"
#include "llvm/Support/SaveAndRestore.h"
#include "llvm/Support/xxhash.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

using namespace neverd;
using namespace neverd::sdk;

namespace neverd::sdk {

struct IRFunctionView {
  struct Origin {
    std::string ObjectId;
    const char *Kind = "decoration";
    const char *Status = "unmapped";
    std::optional<va_t> Address;
    int Sequence = -1;
  };
  struct Line {
    size_t ByteOffset;
    Origin Source;
  };
  struct AssemblyLabel {
    size_t Line;
    std::string Token;
    va_t Address;
  };
  va_t Entry;
  std::string Stage;
  std::string Text;
  std::vector<Line> Lines;
  std::vector<AssemblyLabel> Labels;
  std::optional<SourceDialect> AssemblyLanguage;
  bool Partial = false;
};
struct SourceFunctionView {
  struct Row {
    size_t ByteOffset;
    llvm::StringRef MappingStatus;
    std::vector<va_t> Addresses;
  };
  std::vector<Row> Rows;
  std::map<size_t, x86::AssemblySpelling> Assembly;
  /// Complete JSON objects containing only attributes shared by every page.
  /// Full is empty when function metadata alone exceeds the adapter budget.
  std::string FullMetadata;
  std::string SlimMetadata;
};
} // namespace neverd::sdk

namespace {
/// One source emission's inventory, read only when a data name needs it.
/// The session still owns synchronization, invalidation and the native scan.
auto deferredAccessWidths(Session &S,
                          std::optional<const DataAccessWidths *> &Widths) {
  // Publishing recovered functions and names still precedes source emission.
  // Only the native width scan is deferred.
  (void)S.synchronizeFunctions();
  return [&S, &Widths] {
    if (!Widths)
      Widths = S.dataAccessWidths();
    return *Widths;
  };
}

using IRRowOrigin = IRFunctionView::Origin;
using IRRowSink = std::function<void(llvm::StringRef, const IRRowOrigin &)>;

std::set<std::pair<va_t, int>>
instructionOrigins(const LowFunc &F,
                   const ProcessorImage *Processor = nullptr) {
  std::set<std::pair<va_t, int>> Origins;
  if (Processor) {
    // A processor's original operation PCs have a separate authority:
    // successful bounded bytecode recovery, not native instruction evidence.
    for (const auto &B : F.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Seq >= 0 && Processor->Instructions.contains(Op.Addr))
          Origins.emplace(Op.Addr, Op.Seq);
    return Origins;
  }
  for (const auto &B : F.Blocks)
    for (const auto &Boundary : B.InstructionBoundaries) {
      const auto Ops = checkedInstructionOperations(B, Boundary);
      if (!Boundary.Size || !Ops)
        continue;
      for (const LowOp &Op : *Ops)
        if (Op.Seq >= 0)
          Origins.emplace(Op.Addr, Op.Seq);
    }
  return Origins;
}

std::string rowId(llvm::StringRef Stage, va_t Entry, int Block,
                  llvm::StringRef Kind, size_t Index = 0) {
  return (Stage + ":" + vaHex(Entry) + ":block:" + std::to_string(Block) + ":" +
          Kind + ":" + std::to_string(Index))
      .str();
}

// Both legacy text and mapped pages use these exact emission points. A name or
// operand containing a newline is split into physical rows by the page sink,
// rather than guessed from a parallel line-count model.
void emitLowView(const LowFunc &F, const IRRowSink &Sink,
                 bool CollectAnchors = false,
                 const ProcessorImage *Processor = nullptr) {
  const auto Origins = CollectAnchors ? instructionOrigins(F, Processor)
                                      : std::set<std::pair<va_t, int>>();
  auto Emit = [&](const IRRowOrigin &Origin, auto Write) {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    Write(OS);
    Sink(Text, Origin);
  };
  Emit({"low:" + vaHex(F.Entry) + ":header", "header"}, [&](auto &OS) {
    OS << "; LowIR: " << F.Name << " @ " << vaHex(F.Entry) << "\n";
  });
  for (const auto &B : F.Blocks) {
    Emit({rowId("low", F.Entry, B.Id, "block"), "block"}, [&](auto &OS) {
      OS << "block_" << B.Id << ":  ; [" << vaHex(B.StartAddr) << " - "
         << vaHex(B.EndAddr) << ")\n";
    });
    for (size_t Index = 0; Index < B.Ops.size(); ++Index) {
      const auto &Op = B.Ops[Index];
      IRRowOrigin Origin{rowId("low", F.Entry, B.Id, "op", Index) + ":" +
                             vaHex(Op.Addr) + ":seq:" + std::to_string(Op.Seq),
                         "operation"};
      if (Origins.count({Op.Addr, Op.Seq})) {
        Origin.Address = Op.Addr;
        Origin.Sequence = Op.Seq;
        Origin.Status = "instruction_anchor";
      }
      Emit(Origin, [&](auto &OS) {
        OS << "  " << ndOpName(Op.Opcode);
        if (Op.Output.Size > 0)
          OS << " -> (" << static_cast<int>(Op.Output.Space) << ":"
             << Op.Output.Offset << ":" << Op.Output.Size << ")";
        for (int I = 0; I < Op.NumInputs; ++I)
          OS << " (" << static_cast<int>(Op.Inputs[I].Space) << ":"
             << Op.Inputs[I].Offset << ":" << Op.Inputs[I].Size << ")";
        OS << "\n";
      });
    }
    Emit({rowId("low", F.Entry, B.Id, "successors"), "successors"},
         [&](auto &OS) {
           OS << "  succs: [";
           for (size_t I = 0; I < B.Succs.size(); ++I) {
             if (I)
               OS << ", ";
             OS << B.Succs[I];
           }
           OS << "]\n";
         });
  }
}

void emitHighView(const HighFunc &F, const LowFunc *Low,
                  const HighSourceMap &Sources, const IRRowSink &Sink) {
  const auto Canonical =
      Low ? instructionOrigins(*Low) : std::set<std::pair<va_t, int>>();
  std::optional<HighStatementSourceIndex> Index;
  if (Low)
    Index.emplace(Sources);
  const std::string Prefix = "high:" + vaHex(F.Entry);
  Sink("; HighIR: " + F.Name + " @ " + vaHex(F.Entry) + "\n",
       {Prefix + ":header", "header"});
  Sink("; Params: " + std::to_string(F.Params.size()) +
           ", Locals: " + std::to_string(F.Locals.size()) + "\n",
       {Prefix + ":frame", "header"});
  if (F.ReturnProtection)
    Sink(std::string("; Return protection: PAC, key=") +
             (F.ReturnProtection->BKey ? "IB" : "IA") +
             ", modifier=entry SP, " +
             (F.ReturnProtection->Leaf ? "leaf" : "non-leaf") + "\n",
         {Prefix + ":return-protection", "header"});
  Sink("\n", {Prefix + ":blank"});
  size_t Row = 0;
  for (const auto &S : F.Body)
    printHighStatementRows(
        S, 0, [&](llvm::StringRef Text, const HighStmt *Statement) {
          IRRowOrigin Origin{Prefix + ":row:" + std::to_string(Row++),
                             Statement ? "operation" : "decoration"};
          if (Statement && Index) {
            auto O = Index->lookup(F.Entry, *Statement);
            if (!O)
              O = Index->lookupComputation(F.Entry, *Statement);
            if (O && Canonical.contains({O->Address, O->Sequence})) {
              Origin.Status = "instruction_anchor";
              Origin.Address = O->Address;
              Origin.Sequence = O->Sequence;
            }
          }
          Sink(Text, Origin);
        });
}

void emitMedView(const MedFunc &F, const LowFunc *Low, const IRRowSink &Sink) {
  const auto LowOrigins =
      Low ? instructionOrigins(*Low) : std::set<std::pair<va_t, int>>();
  auto Emit = [&](const IRRowOrigin &Origin, auto Write) {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    Write(OS);
    Sink(Text, Origin);
  };
  Emit({"med:" + vaHex(F.Entry) + ":header", "header"}, [&](auto &OS) {
    OS << "; MedIR: " << F.Name << " @ " << vaHex(F.Entry) << "\n";
  });
  Emit({"med:" + vaHex(F.Entry) + ":frame", "header"}, [&](auto &OS) {
    OS << "; CC: " << static_cast<int>(F.CC) << " FrameSize: " << F.FrameSize
       << "\n";
  });
  for (const auto &B : F.Blocks) {
    Emit({rowId("med", F.Entry, B.Id, "block"), "block"},
         [&](auto &OS) { OS << "block_" << B.Id << ":\n"; });
    for (size_t Index = 0; Index < B.Phis.size(); ++Index) {
      const auto &Phi = B.Phis[Index];
      Emit({rowId("med", F.Entry, B.Id, "phi", Index), "phi", "synthetic"},
           [&](auto &OS) {
             OS << "  PHI " << Phi.Output.display() << " = [";
             for (size_t I = 0; I < Phi.Args.size(); ++I) {
               if (I)
                 OS << ", ";
               OS << "b" << Phi.Args[I].first << ":"
                  << Phi.Args[I].second.display();
             }
             OS << "]\n";
           });
    }
    for (size_t Index = 0; Index < B.Ops.size(); ++Index) {
      const auto &Op = B.Ops[Index];
      IRRowOrigin Origin{
          rowId("med", F.Entry, B.Id, "op", Index) + ":" + vaHex(Op.Addr) +
              ":seq:" + std::to_string(Op.OriginSeq),
          "operation", Op.OriginSeq < 0 ? "synthetic" : "unmapped"};
      if (Op.OriginSeq >= 0 && LowOrigins.count({Op.Addr, Op.OriginSeq})) {
        Origin.Address = Op.Addr;
        Origin.Sequence = Op.OriginSeq;
        Origin.Status = "instruction_anchor";
      }
      Emit(Origin, [&](auto &OS) {
        OS << "  " << ndOpName(Op.Opcode);
        if (Op.Output.Id >= 0)
          OS << " " << Op.Output.display() << " =";
        for (int I = 0; I < Op.NumInputs; ++I)
          OS << " " << Op.Inputs[I].display();
        // Source views leave this store out: say so where the IR shows it.
        if (Op.PrologueSave)
          OS << " ; prologue save";
        if (Op.ReturnAddressRead)
          OS << " ; return address";
        OS << "\n";
      });
    }
    Emit({rowId("med", F.Entry, B.Id, "successors"), "successors"},
         [&](auto &OS) {
           OS << "  succs: [";
           for (size_t I = 0; I < B.Succs.size(); ++I) {
             if (I)
               OS << ", ";
             OS << B.Succs[I];
           }
           OS << "]\n";
         });
  }
}
} // namespace

// ===--------------------------------------------------------------------===//
// Single-function decompilation
// ===--------------------------------------------------------------------===//

namespace {
const Session::FunctionSource *partialSource(Session &S, va_t Entry);

/// Why \p Entry has no HighIR, naming the pipeline's audit disposition when
/// it recorded one (for example a rejected or absorbed candidate), and the
/// section of \p Img that holds it where that section runs no code: a
/// function asked for at an address of its data has no instructions there.
std::string missingHighFunctionReason(const PipelineResult &Result,
                                      const BinaryImage &Img,
                                      neverd_va_t Entry) {
  std::string Reason = missingPipelineFunctionReason(
      Result, Entry, "function not found in HighIR");
  // A hybrid image's code for another processor is code, but not of the
  // processor the image is read as: the other view reads it.
  if (Img.foreignHybridCodeAt(Entry))
    return Reason + ": 0x" + llvm::utohexstr(Entry) +
           (Img.Arch == Arch::X64
                ? " is AArch64 code of a hybrid image, which its x64 view "
                  "does not read"
                : " is x64 code of a hybrid image, which its AArch64 view "
                  "does not read; its x64 view (hybrid_view x64) does");
  if (const Section *Holder = Img.getSectionFor(Entry);
      Holder && !Holder->isExecutable())
    Reason += ": 0x" + llvm::utohexstr(Entry) + " lies in " +
              (Holder->Name.empty() ? std::string("a section") : Holder->Name) +
              ", which the image does not execute; it holds data, and no "
              "code starts there";
  return Reason;
}

std::string refusedFunctionNotes(const PipelineResult &Result,
                                 const std::set<va_t> &AlreadyNoted) {
  std::vector<const PipelineFunctionAudit *> Refused;
  for (const PipelineFunctionAudit &Audit : Result.FunctionAudits)
    if (!AlreadyNoted.count(Audit.Entry))
      switch (Audit.Disposition) {
      case PipelineFunctionDisposition::RejectedLowIR:
      case PipelineFunctionDisposition::RejectedIncomplete:
      case PipelineFunctionDisposition::RejectedUnwindlessNonLeaf:
      case PipelineFunctionDisposition::MedIRFailed:
        Refused.push_back(&Audit);
        break;
      default:
        break;
      }
  llvm::sort(Refused,
             [](const auto *A, const auto *B) { return A->Entry < B->Entry; });
  std::string Notes;
  for (const PipelineFunctionAudit *Audit : Refused) {
    std::string Name = Audit->Name.empty()
                           ? "sub_" + llvm::utohexstr(Audit->Entry)
                           : Audit->Name;
    Notes += notDecompiledNote(Name, Audit->Entry, functionAuditReason(*Audit));
  }
  return Notes.empty() ? Notes : Notes + "\n";
}

/// A note for each function the unit's LLVM module declares only, which
/// follows the pipeline's: its body refused a stale address, for the reason
/// the emitter gives.
std::string leftOutDefinitionNotes(const PipelineResult &Result) {
  std::vector<const PipelineFunctionAudit *> LeftOut;
  for (const PipelineFunctionAudit &Audit : Result.FunctionAudits)
    if (!Audit.LLVMDiagnostic.empty())
      LeftOut.push_back(&Audit);
  llvm::sort(LeftOut,
             [](const auto *A, const auto *B) { return A->Entry < B->Entry; });
  std::string Notes;
  for (const PipelineFunctionAudit *Audit : LeftOut)
    Notes += notDecompiledNote(
        Audit->Name.empty() ? "sub_" + llvm::utohexstr(Audit->Entry)
                            : Audit->Name,
        Audit->Entry, "llvm-emission-failed; " + Audit->LLVMDiagnostic);
  return Notes.empty() ? Notes : Notes + "\n";
}

} // namespace

/// Whether the program has local types, whose records a unit defines: a
/// context made for the user's declarations alone holds none.
static bool holdsLocalTypes(const LocalTypesDebugContext &Local) {
  return Local.library().size() != 0;
}

/// The source \p Route emitted for \p Entry under the current pipeline, if it
/// holds what the caller needs: a map when \p SourceMap asks for one.
static const char *cachedSource(Session &S, va_t Entry,
                                Session::SourceRoute Route,
                                CSourceMap *SourceMap) {
  const Session::FunctionSource *Source = S.findFunctionSource(Entry, Route);
  if (!Source || (SourceMap && !Source->Map))
    return nullptr;
  if (SourceMap) {
    *SourceMap = *Source->Map;
    SourceMap->Recognitions = &S.PipeResult.LibraryRecognitions;
  }
  // The cached string already knows its byte count, including where to copy
  // the terminator. A warm query only needs one pass over the source.
  const size_t Bytes = Source->Text.size() + 1;
  auto *Copy = static_cast<char *>(std::malloc(Bytes));
  if (Copy)
    std::memcpy(Copy, Source->Text.c_str(), Bytes);
  return Copy;
}

/// Keep what an emission of \p Entry's source produced and return a copy for
/// the caller.  Empty output is a refusal and is not kept.
static const char *keptSource(Session &S, va_t Entry,
                              Session::SourceRoute Route, std::string Text,
                              const CSourceMap *SourceMap) {
  const char *Result = dupStr(Text);
  if (!Text.empty())
    S.rememberFunctionSource(Entry, Route, std::move(Text), SourceMap);
  return Result;
}

/// Why C emission refused: the C type layer throws for a type C cannot
/// spell, which ends the decompile with that reason, not the process.
static std::string emissionFailure(const std::exception &Error) {
  return std::string("C emission failed: ") + Error.what();
}

/// The NativeSEHSelections of \p R's run whose native lowering took but
/// whose LLVM C cannot be written: each one the unit leaves out, or all of
/// them when the unit has no C. Their machine-faithful attempt served that
/// lowering alone, so their C is their analysis view's.
static std::set<va_t> unprintedNativeSEHSelections(PipelineRunner &R,
                                                   DebugContext *Debug) {
  const std::set<va_t> &Selected = R.Result.NativeSEHSelections;
  if (Selected.empty() || !R.Result.LlvmModule)
    return Selected;
  CEmitterOptions COpts;
  COpts.TheArch = R.Img.Arch;
  COpts.Format = R.Img.abiFormat();
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  COpts.RefusedDefinitions = &Refused;
  std::string Text;
  llvm::raw_string_ostream TextOS(Text);
  try {
    if (!LLVMCEmitter().emit(*R.Result.LlvmModule, TextOS, COpts, Debug,
                             &R.Img))
      return Selected;
  } catch (const std::exception &) {
    return Selected;
  }
  std::set<va_t> Unprinted;
  for (const auto &Definition : Refused)
    if (Selected.count(Definition.Entry))
      Unprinted.insert(Definition.Entry);
  return Unprinted;
}

static int prepareFunction(neverd_session_t Sess, neverd_va_t &FuncEntry,
                           Session::PipelineDepth Depth) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  S->clearError();
  try {
    if (!S->Loaded) {
      S->setError("no binary loaded");
      return 0;
    }
    if (S->Processor) {
      S->setError("this analysis requires a native instruction set");
      return 0;
    }
    FuncEntry = S->Img.ppc64GlobalEntry(FuncEntry);
    // Bytecode views own a whole program, not a native function selection.
    if (S->Img.Arch == Arch::EVM || S->Img.Arch == Arch::SBF)
      return S->ensurePipeline(Depth) ? 1 : 0;
    if (auto Reason = missingARMModeReason(S->Img, FuncEntry)) {
      S->setError(*Reason);
      return 0;
    }
    if (S->Img.Format == BinaryFormat::COFF && !S->ExceptionHandlersSettled) {
      // Handler discovery can grow metadata that the borrowed CFG facts
      // read.  When it adds anything, even if it then throws, they are
      // dropped before any reads them again; nothing reads them during it.
      // Each call scans every record, so once discovery can add nothing for
      // any function, preparing one skips it.
      const auto Before = coff_loader::exceptionHandlerState(S->Img);
      {
        const llvm::scope_exit Retire([&] {
          if (coff_loader::exceptionHandlerState(S->Img) != Before) {
            S->resetAnalysisCache();
            S->ReferenceImage.reset();
            S->FunctionReferences.reset();
          }
        });
        coff_loader::ensureExceptionHandlers(S->Img, {FuncEntry});
      }
      S->ExceptionHandlersSettled =
          coff_loader::exceptionHandlersSettled(S->Img);
    }

    if (!S->PipeRan) {
      // What a result since let go selected is not for this run to read again.
      S->OnlyFunctionEntries = S->RestrictedFunctionEntries;
      S->OnlyFunctionEntries.insert(FuncEntry);
    } else if (!S->OnlyFunctionEntries.empty() &&
               !S->OnlyFunctionEntries.count(FuncEntry)) {
      S->selectFunction(FuncEntry);
    }
    return S->ensurePipeline(Depth) ? 1 : 0;
  } catch (const std::exception &Error) {
    S->setError(std::string("function analysis failed: ") + Error.what());
  } catch (...) {
    S->setError("unexpected function analysis failure");
  }
  return 0;
}

static int prepareFunction(neverd_session_t Sess, neverd_va_t &FuncEntry,
                           bool NeedHighIR) {
  return prepareFunction(Sess, FuncEntry,
                         NeedHighIR ? Session::PipelineDepth::HighIR
                                    : Session::PipelineDepth::Analysis);
}

namespace {
std::optional<va_t> initialViewEntry(Session &S) {
  const auto &Functions = S.Functions;
  if (S.Img.Arch != Arch::X64 || Functions.empty() ||
      Functions.size() > kInitialViewGraphFunctions)
    return std::nullopt;
  uint64_t Bytes = 0;
  llvm::DenseMap<va_t, size_t> Starts;
  for (size_t I = 0; I < Functions.size(); ++I) {
    const FuncInfo &F = Functions[I];
    Starts.try_emplace(F.Entry, I);
    if (F.Size <= kInitialViewGraphBodyBytes)
      Bytes += F.Size;
  }
  Decoder Dec;
  if (Bytes > kInitialViewGraphBytes || !Dec.init(S.Img))
    return std::nullopt;
  std::vector<std::vector<size_t>> Calls(Functions.size());
  for (size_t I = 0; I < Functions.size(); ++I) {
    const FuncInfo &F = Functions[I];
    if (!F.Size || F.Size > kInitialViewGraphBodyBytes)
      continue;
    auto &Targets = Calls[I];
    decodeNativeRange(S.Img, Dec, F.Entry, F.Size, F.Size,
                      [&](const DecodedInsn &DI, const uint8_t *, int) {
                        const va_t To = Dec.directCallTarget(DI);
                        if (To != InvalidVA)
                          if (const auto It = Starts.find(To);
                              It != Starts.end())
                            Targets.push_back(It->second);
                        return true;
                      });
    llvm::sort(Targets);
    Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
  }
  // Only the scheduling order uses these decoded direct edges. The pipeline
  // still proves each selected function from the image and current overrides.
  std::vector<size_t> Seen(Functions.size(), Functions.size()), Pending;
  size_t Best = 1;
  std::optional<va_t> Entry;
  for (size_t I = 0; I < Functions.size(); ++I) {
    if (Calls[I].empty())
      continue;
    Pending.assign(1, I);
    Seen[I] = I;
    size_t Count = 1, Work = 0;
    while (!Pending.empty() && Count < kInitialViewReachableFunctions &&
           Work < kInitialViewReachableEdges) {
      const size_t From = Pending.back();
      Pending.pop_back();
      for (const size_t To : Calls[From]) {
        if (++Work > kInitialViewReachableEdges)
          break;
        if (Seen[To] == I)
          continue;
        Seen[To] = I;
        ++Count;
        Pending.push_back(To);
        if (Count == kInitialViewReachableFunctions)
          break;
      }
    }
    if (Count > Best ||
        (Entry && Count == Best && Functions[I].Entry < *Entry)) {
      Best = Count;
      Entry = Functions[I].Entry;
    }
  }
  return Entry;
}
} // namespace

static const char *warmFunctionsJson(neverd_session_t Sess,
                                     neverd_va_t FirstEntry, int MaxFunctions,
                                     bool InitialView) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  try {
    if (!S->Loaded) {
      S->setError("no binary loaded");
      return nullptr;
    }
    std::optional<AnalysisCacheWarmup> Warmup;
    std::optional<va_t> Selected, Next;
    // A PE function's preparation keeps this state unless its handler
    // discovery adds metadata, which after a full load it does not.  Bytecode
    // images have no C view to prepare.
    if (S->Img.Arch != Arch::EVM && S->Img.Arch != Arch::SBF &&
        S->synchronizeFunctions()) {
      // ensurePipeline drops analysis state from before the current
      // signature feature generation.  The state built here belongs to the
      // current one, so record it as ensurePipeline would after a run.
      if (S->PipelineFeatureGeneration != S->SigDB.featureGeneration()) {
        S->clearPipeline();
        S->PipelineFeatureGeneration = S->SigDB.featureGeneration();
      }
      // The function list as the first selection reads it, built here, where
      // nothing waits, rather than in that selection.
      S->refreshFunctionList();
      // So is the index its C view's names are resolved in.
      (void)S->functionIndexNamed({});
      // Paged references share these image facts with recovered disassembly.
      (void)S->referenceImageIndex();
      // The C view of the first function opened reads the widths of the
      // image's data accesses, which scanning every function finds.  Scan
      // them here, where nothing waits, as that view would; the session
      // keeps them while the functions' extents stay.
      S->dataAccessWidths();
      // Selections read bodies and graphs (x86-64), or the signature bodies
      // of the callees they leave out (where each call's setup gives its
      // arguments), that warming builds a page of functions at a time.
      {
        if (InitialView) {
          Selected = initialViewEntry(*S);
          FirstEntry = Selected.value_or(FirstEntry);
        }
        const FunctionPage Page = functionPage(*S, FirstEntry, MaxFunctions);
        std::vector<va_t> Entries;
        Entries.reserve(Page.Functions.size());
        for (const FuncInfo *F : Page.Functions)
          Entries.push_back(F->Entry);
        PipelineOptions Opts;
        S->applyAnalysisOptions(Opts);
        Opts.AnalysisCache = &S->analysisCache();
        const UserFactReads::Held Held(S->UserReads);
        Warmup = Pipeline().warmAnalysisCache(S->Img, Opts, S->decompileDebug(),
                                              Entries);
        Next = Page.NextEntry;
      }
      // The prototypes of callees are read by the names the image states
      // for them; read those here too.
      if (const LocalTypesDebugContext *Local = S->LocalTypesDbg.get()) {
        Local->indexStatedNames();
        Local->prepareDefinitions();
      }
      // So is what the C emitter reads of the image for every unit.
      (void)S->cEmitter();
    }
    llvm::json::Object Result;
    Result["available"] = Warmup.has_value();
    if (Selected && Warmup && Warmup->Prepared)
      Result["initial_entry"] = vaHex(*Selected);
    Result["prepared"] = static_cast<int64_t>(Warmup ? Warmup->Prepared : 0);
    Result["full"] = Warmup && Warmup->Full;
    Result["next_entry"] =
        Warmup && Next ? llvm::json::Value(vaHex(*Next)) : nullptr;
    // What neverd_prepare_call_summaries_json can solve for this image.
    Result["call_summaries"] = S->Img.Arch == Arch::X64;
    return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
  } catch (const std::exception &Error) {
    S->setError(std::string("function preparation failed: ") + Error.what());
  } catch (...) {
    S->setError("unexpected function preparation failure");
  }
  return nullptr;
}

const char *neverd_warm_functions_json(neverd_session_t Sess,
                                       neverd_va_t FirstEntry,
                                       int MaxFunctions) {
  return warmFunctionsJson(Sess, FirstEntry, MaxFunctions, false);
}

const char *neverd_warm_initial_view_json(neverd_session_t Sess) {
  return warmFunctionsJson(Sess, 0, 1, true);
}

const char *neverd_prepare_call_summaries_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  try {
    if (!S->Loaded) {
      S->setError("no binary loaded");
      return nullptr;
    }
    const bool Available = S->Img.Arch == Arch::X64;
    bool Ready = false;
    if (Available && S->synchronizeFunctions()) {
      // As in warming: the state built here belongs to the current signature
      // feature generation, which ensurePipeline would otherwise drop.
      if (S->PipelineFeatureGeneration != S->SigDB.featureGeneration()) {
        S->clearPipeline();
        S->PipelineFeatureGeneration = S->SigDB.featureGeneration();
      }
      PipelineOptions Opts;
      S->applyAnalysisOptions(Opts);
      Opts.AnalysisCache = &S->analysisCache();
      bool Solved = false;
      {
        const UserFactReads::Held Held(S->UserReads);
        Ready = Pipeline().prepareCallSummaries(S->Img, Opts,
                                                S->decompileDebug(), &Solved);
      }
      // The kept analysis and C read each run's own callee summaries; the
      // next request reads the image's.  Summaries the session already held
      // leave both as they are.
      if (Solved)
        S->clearPipelineResult();
    }
    llvm::json::Object Result;
    Result["available"] = Available;
    Result["ready"] = Ready;
    return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
  } catch (const std::exception &Error) {
    S->setError(std::string("call summary preparation failed: ") +
                Error.what());
  } catch (...) {
    S->setError("unexpected call summary preparation failure");
  }
  return nullptr;
}

namespace {
/// The name of data the user gave \p Addr: a function's is the page's to apply.
const std::string *userDataName(Session &S, va_t Addr) {
  const auto Name = S.Renames.find(Addr);
  return Name != S.Renames.end() && !S.functionIndexAt(Addr) ? &Name->second
                                                             : nullptr;
}

/// What the user states of \p Addr that a view reads, as two hashes, zero for
/// what the user does not state.
std::pair<uint64_t, uint64_t>
userFactHashes(Session &S, va_t Addr,
               const std::map<va_t, std::string> &Declarations) {
  std::pair<uint64_t, uint64_t> Hashes{0, 0};
  if (const std::string *Name = userDataName(S, Addr))
    Hashes.first = llvm::xxh3_64bits(*Name) | 1;
  if (const auto Declaration = Declarations.find(Addr);
      Declaration != Declarations.end())
    Hashes.second = llvm::xxh3_64bits(Declaration->second) | 1;
  return Hashes;
}

/// \p Reads' digest of what the user states of them now, zero for nothing.
uint64_t userFactsDigest(Session &S, llvm::ArrayRef<va_t> Reads) {
  const std::map<va_t, std::string> Declarations = S.functionDeclarations();
  if (S.Renames.empty() && Declarations.empty())
    return 0;
  std::string Stated;
  for (const va_t Addr : Reads) {
    const auto Hashes = userFactHashes(S, Addr, Declarations);
    if (!Hashes.first && !Hashes.second)
      continue;
    Stated.append(reinterpret_cast<const char *>(&Addr), sizeof(Addr));
    Stated.append(reinterpret_cast<const char *>(&Hashes), sizeof(Hashes));
  }
  return Stated.empty() ? 0 : llvm::xxh3_64bits(Stated);
}

/// What neverd_user_reads wrote: its digest, the addresses, and the hashes of
/// what the user stated of each that had any.
struct ReadUserFacts {
  uint64_t Digest = 0;
  std::vector<va_t> Addresses;
  std::map<va_t, std::pair<uint64_t, uint64_t>> Stated;
};

std::optional<ReadUserFacts> parseUserReads(llvm::StringRef Text) {
  ReadUserFacts Read;
  const auto [First, Rest] = Text.split('\n');
  llvm::SmallVector<llvm::StringRef, 32> Words;
  First.split(Words, ' ');
  if (Words.empty() || Words.front().getAsInteger(16, Read.Digest))
    return std::nullopt;
  Read.Addresses.reserve(Words.size() - 1);
  for (const llvm::StringRef Word : llvm::ArrayRef(Words).drop_front()) {
    uint64_t Addr = 0;
    if (Word.getAsInteger(16, Addr))
      return std::nullopt;
    Read.Addresses.push_back(static_cast<va_t>(Addr));
  }
  llvm::SmallVector<llvm::StringRef, 8> Rows;
  Rest.split(Rows, '\n', -1, /*KeepEmpty=*/false);
  for (const llvm::StringRef Row : Rows) {
    llvm::SmallVector<llvm::StringRef, 3> Fields;
    Row.split(Fields, ' ');
    uint64_t Addr = 0, Name = 0, Declaration = 0;
    if (Fields.size() != 3 || Fields[0].getAsInteger(16, Addr) ||
        Fields[1].getAsInteger(16, Name) ||
        Fields[2].getAsInteger(16, Declaration))
      return std::nullopt;
    Read.Stated.emplace(static_cast<va_t>(Addr), std::pair(Name, Declaration));
  }
  return Read;
}
} // namespace

const Session::SymbolNameIndex &Session::symbolNames() const {
  if (!SymbolNames || SymbolNames->Symbols != Img.Symbols.data() ||
      SymbolNames->Count != Img.Symbols.size()) {
    SymbolNameIndex Index;
    Index.Symbols = Img.Symbols.data();
    Index.Count = Img.Symbols.size();
    Index.ByName.reserve(Index.Count);
    for (const Symbol &Sym : Img.Symbols)
      Index.ByName.emplace(Sym.Name, &Sym);
    Index.FunctionLinkNames =
        collectImageFunctionLinkNames(Img, Img.abiFormat(), Img.Arch);
    SymbolNames = std::move(Index);
  }
  return *SymbolNames;
}

const char *neverd_user_reads(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  const std::vector<va_t> Reads = S->UserReads.addresses();
  std::string Text = llvm::utohexstr(userFactsDigest(*S, Reads));
  for (const va_t Addr : Reads) {
    Text += ' ';
    Text += llvm::utohexstr(Addr);
  }
  const std::map<va_t, std::string> Declarations = S->functionDeclarations();
  if (!S->Renames.empty() || !Declarations.empty())
    for (const va_t Addr : Reads) {
      const auto Hashes = userFactHashes(*S, Addr, Declarations);
      if (Hashes.first || Hashes.second)
        Text += '\n' + llvm::utohexstr(Addr) + ' ' +
                llvm::utohexstr(Hashes.first) + ' ' +
                llvm::utohexstr(Hashes.second);
    }
  return dupStr(Text);
}

int neverd_user_reads_hold(neverd_session_t Sess, const char *Reads) {
  auto *S = toSession(Sess);
  if (!S || !Reads)
    return 0;
  S->clearError();
  const auto Read = parseUserReads(Reads);
  return Read && userFactsDigest(*S, Read->Addresses) == Read->Digest;
}

const char *neverd_user_reads_renamed_json(neverd_session_t Sess,
                                           const char *Reads) {
  auto *S = toSession(Sess);
  if (!S || !Reads)
    return nullptr;
  S->clearError();
  const auto Read = parseUserReads(Reads);
  if (!Read)
    return nullptr;
  const std::map<va_t, std::string> Declarations = S->functionDeclarations();
  llvm::json::Array Renamed;
  for (const va_t Addr : Read->Addresses) {
    const auto Now = userFactHashes(*S, Addr, Declarations);
    const auto Then = Read->Stated.find(Addr);
    const std::pair<uint64_t, uint64_t> Was =
        Then != Read->Stated.end() ? Then->second
                                   : std::pair<uint64_t, uint64_t>{0, 0};
    // A declaration reaches more than a spelling, and a name taken away is the
    // engine's to say.
    if (Now.second != Was.second || (Was.first && !Now.first))
      return nullptr;
    if (Now.first == Was.first)
      continue;
    // What the emitter decides of a name beyond its spelling (noteImageObject).
    const std::string &Name = *userDataName(*S, Addr);
    if (canonicalizeCProjectionIdentifier(Name, "nd_symbol") != Name ||
        libc::headerOfDataObject(Name) ||
        S->symbolNames().FunctionLinkNames.count(Name))
      return nullptr;
    Renamed.push_back(
        llvm::json::Object{{"addr", vaHex(Addr)}, {"name", Name}});
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Renamed))));
}

int neverd_call_summaries_held(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return 0;
  PipelineOptions Opts;
  S->applyAnalysisOptions(Opts);
  Opts.AnalysisCache = &S->analysisCache();
  return Pipeline().holdsCallSummaries(S->Img, Opts, S->decompileDebug());
}

const char *neverd_prefill_callees_json(neverd_session_t Sess, int First,
                                        int MaxCallees) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  try {
    if (!S->Loaded) {
      S->setError("no binary loaded");
      return nullptr;
    }
    std::optional<AnalysisCacheWarmup> Prefilled;
    std::optional<size_t> Next;
    // The summaries belong to the session's current functions and signature
    // generation; a change since leaves none to read the callees under.
    if (S->Img.Arch == Arch::X64 && S->synchronizeFunctions() &&
        S->PipelineFeatureGeneration == S->SigDB.featureGeneration()) {
      PipelineOptions Opts;
      S->applyAnalysisOptions(Opts);
      Opts.AnalysisCache = &S->analysisCache();
      const UserFactReads::Held Held(S->UserReads);
      Prefilled = Pipeline().prefillCalleeSignatures(
          S->Img, Opts, S->decompileDebug(),
          static_cast<size_t>(std::max(First, 0)),
          static_cast<size_t>(std::clamp(MaxCallees, 1, 4096)), Next);
    }
    llvm::json::Object Result;
    Result["available"] = Prefilled.has_value();
    Result["prepared"] =
        static_cast<int64_t>(Prefilled ? Prefilled->Prepared : 0);
    Result["full"] = Prefilled && Prefilled->Full;
    Result["next"] = Next ? llvm::json::Value(static_cast<int64_t>(*Next))
                          : llvm::json::Value(nullptr);
    return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
  } catch (const std::exception &Error) {
    S->setError(std::string("callee prefill failed: ") + Error.what());
  } catch (...) {
    S->setError("unexpected callee prefill failure");
  }
  return nullptr;
}

int neverd_prepare_function(neverd_session_t Sess, neverd_va_t FuncEntry) {
  if (auto *S = toSession(Sess); S && S->Processor)
    return prepareProcessorView(*S, FuncEntry, "source");
  return prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/true);
}

static std::optional<FastPageKind> fastPageKind(llvm::StringRef Stage) {
  if (Stage == "fast")
    return FastPageKind::Fast;
  if (Stage == "fast-bounded")
    return FastPageKind::Bounded;
  if (Stage == "fast-local")
    return FastPageKind::Local;
  if (Stage == "fast-preview")
    return FastPageKind::Preview;
  return std::nullopt;
}

static Session::PipelineDepth viewDepth(llvm::StringRef Stage) {
  if (Stage == "cfg" || Stage == "low" || Stage == "call_sites")
    return Session::PipelineDepth::LowIR;
  if (Stage == "med" || Stage == "llvm" || Stage == "llvmc")
    return Session::PipelineDepth::Analysis;
  return Session::PipelineDepth::HighIR;
}

int neverd_forget_function_analysis(neverd_session_t Sess,
                                    neverd_va_t FuncEntry) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return 0;
  }
  try {
    // The input and admitted function inventory have not changed. In
    // particular, keep entries discovered by an earlier pipeline even when
    // the input has no corresponding symbol-table row.
    S->clearPipelineResult();
    if (S->Img.Arch == Arch::EVM || S->Img.Arch == Arch::SBF) {
      S->OnlyFunctionEntries.clear();
    } else
      S->OnlyFunctionEntries = {FuncEntry};
    return 1;
  } catch (const std::exception &Error) {
    S->setError(std::string("function refresh failed: ") + Error.what());
  } catch (...) {
    S->setError("unexpected function refresh failure");
  }
  return 0;
}

int neverd_prepare_function_view(neverd_session_t Sess, neverd_va_t FuncEntry,
                                 const char *Representation) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  const llvm::StringRef Stage = Representation ? Representation : "";
  if (S->Processor)
    return prepareProcessorView(*S, FuncEntry, Stage);
  // The fast reader owns its interprocedural facts and page preparation.
  if (fastPageKind(Stage))
    return 1;
  if (Stage != "cfg" && Stage != "call_sites" && Stage != "low" &&
      Stage != "med" && Stage != "high" && Stage != "llvm" &&
      Stage != "llvmc" && Stage != "source" && !isAssemblyView(Stage) &&
      !sourceDialectFromKey(Stage)) {
    S->setError("invalid function view");
    return 0;
  }
  return prepareFunction(Sess, FuncEntry, viewDepth(Stage));
}

/// Buffer projection belongs to the two full C views, not to an analyst's
/// replacement types, inferred machine alignment or a particular caller.
static bool frameBufferView(Session::SourceRoute Route,
                            const SourceViewOptions &Options) {
  return (Route == Session::SourceRoute::ImageViewC ||
          Route == Session::SourceRoute::LLVMC) &&
         Options.StackFrame.empty() && Options.VariableTypes.empty() &&
         Options.VariableEdits.empty() && Options.CallTypes.empty();
}

static bool completeFrameBody(const LowFunc *F) {
  return F && F->hasCompleteLiftCoverage() &&
         F->UnsafeIndirectBranchAddresses.empty();
}

static void applyBufferAccess(CEmitterOptions &Opts, const Session &S,
                              va_t Entry, Session::SourceRoute Route) {
  if (S.Img.Arch != Arch::X64 || !frameBufferView(Route, S.SourceOptions) ||
      S.PipeResult.CallPrototypeArguments.count(Entry))
    return;
  const auto *Body = S.findMedFunc(Entry);
  if (Body && sourceBufferByteCopies(*Body, S.Img) &&
      completeFrameBody(S.findLowFunc(Entry)))
    Opts.UseUnalignedPointers = false;
}

static const char *decompileHighC(neverd_session_t Sess, neverd_va_t FuncEntry,
                                  CSourceMap *SourceMap,
                                  Session::SourceRoute Route) {
  if (auto *S = toSession(Sess); S && S->Processor) {
    if (!prepareProcessorView(*S, FuncEntry, "c"))
      return dupStr(std::string());
    return cachedSource(*S, FuncEntry, Session::SourceRoute::ImageViewC,
                        SourceMap);
  }
  if (!prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/true))
    return dupStr(std::string());
  auto *S = toSession(Sess);

  if (S->PipeResult.EVM || S->PipeResult.SBF) {
    // Both C views emit the same whole program, including when the caller
    // selects another instruction. The pipeline owns its cached lifetime.
    constexpr auto ProgramRoute = Session::SourceRoute::PlainC;
    if (const char *Cached =
            cachedSource(*S, S->Img.Entry, ProgramRoute, nullptr))
      return Cached;
    auto Output = S->PipeResult.EVM ? evm::emitC(*S->PipeResult.EVM)
                                    : sbf::emitC(*S->PipeResult.SBF);
    if (!Output) {
      S->setError(llvm::toString(Output.takeError()));
      return dupStr(std::string());
    }
    if (Output->size() > kMaxCachedBytecodeSourceBytes)
      return dupStr(*Output);
    return keptSource(*S, S->Img.Entry, ProgramRoute, std::move(*Output),
                      nullptr);
  }

  const bool PlainC = Route != Session::SourceRoute::HighC;
  if (const char *Cached = cachedSource(*S, FuncEntry, Route, SourceMap))
    return Cached;

  std::set<va_t> MsvcBodies;
  if (PlainC && !S->prepareMsvcSourceBodies(
                    FuncEntry, Session::PipelineDepth::HighIR, MsvcBodies))
    return dupStr(std::string());
  const HighFunc *HF = S->findHighFunc(FuncEntry);
  if (!HF) {
    if (Route == Session::SourceRoute::ImageViewC && !SourceMap) {
      try {
        if (const auto *Source = partialSource(*S, FuncEntry))
          return dupStr(Source->Text);
      } catch (const std::exception &Error) {
        S->setError(emissionFailure(Error));
        return dupStr(std::string());
      }
    }
    S->setError(missingHighFunctionReason(S->PipeResult, S->Img, FuncEntry));
    return dupStr(std::string());
  }

  // A single-function view needs its native EH handlers, not every function
  // from an earlier whole-image analysis. Follow only authenticated clauses;
  // include nested handlers once and retain their original ABI.
  // Indexed only for a view with handlers to follow.
  std::map<va_t, const HighFunc *> ByEntry;
  const auto handlerAt = [&](va_t Entry) -> const HighFunc * {
    if (ByEntry.empty())
      for (const HighFunc &Func : S->PipeResult.HighFuncs)
        ByEntry[Func.Entry] = &Func;
    const auto It = ByEntry.find(Entry);
    return It == ByEntry.end() ? nullptr : It->second;
  };
  std::set<va_t> Included = {HF->Entry};
  std::vector<const HighFunc *> Needed = {HF};
  for (va_t Entry : MsvcBodies)
    if (!Included.count(Entry))
      if (const HighFunc *Body = handlerAt(Entry)) {
        Needed.push_back(Body);
        Included.insert(Entry);
      }
  // Termination handlers and filter callbacks are out-of-line funclets
  // gathered only so their bodies can fill a `__finally` or an `__except`
  // expression; unlike C++ catch funclets they are not themselves printed in
  // this view, so keep them out of the requested set.
  std::set<va_t> SEHFuncletSources;
  for (size_t I = 0; I < Needed.size(); ++I) {
    // A function's Microsoft C++ tables name its funclets, each state's
    // unwind funclet among them, whether or not a region of the body names
    // it; the lowered C names them all (writeMsvcSupport).
    if (const auto &EH = Needed[I]->ExceptionMetadata; EH && EH->Cxx) {
      const auto Add = [&](va_t Entry) {
        if (const HighFunc *Funclet = Entry ? handlerAt(Entry) : nullptr;
            Funclet && Included.insert(Entry).second)
          Needed.push_back(Funclet);
      };
      for (const CxxUnwindAction &Action : EH->Cxx->UnwindMap)
        if (Action.Kind == CxxUnwindAction::ActionKind::Direct)
          Add(Action.ActionVA);
      for (const CxxTryBlock &Try : EH->Cxx->TryBlocks)
        for (const CxxCatchHandler &Handler : Try.Handlers)
          Add(Handler.HandlerVA);
    }
    walkStmts(Needed[I]->Body, [&](const HighStmt &Stmt) {
      if (Stmt.Kind == StmtKind::SEHTry) {
        for (const auto &Clause : Stmt.EHClauses)
          if ((Clause.Kind == HighEHClauseKind::SEHFinally ||
               (Clause.Kind == HighEHClauseKind::SEHExcept &&
                Clause.FilterOrActionVA && !Clause.FilterValue)) &&
              Clause.FilterOrActionVA != FuncEntry)
            if (const HighFunc *Handler = handlerAt(Clause.FilterOrActionVA);
                Handler && Included.insert(Clause.FilterOrActionVA).second) {
              Needed.push_back(Handler);
              SEHFuncletSources.insert(Clause.FilterOrActionVA);
            }
        return;
      }
      if (Stmt.Kind != StmtKind::CxxTry)
        return;
      for (const auto &Clause : Stmt.EHClauses) {
        const va_t Entry = Clause.Kind == HighEHClauseKind::CxxCleanup
                               ? Clause.FilterOrActionVA
                               : Clause.HandlerVA;
        if (const HighFunc *Handler = handlerAt(Entry);
            Handler && Included.insert(Entry).second)
          Needed.push_back(Handler);
      }
    });
  }
  std::vector<HighFunc> Related;
  Related.reserve(Needed.size());
  for (const HighFunc *Func : Needed)
    Related.push_back(*Func);
  attachSEHFinallyBodies(Related, S->Img.Arch);
  if (!PlainC)
    attachCxxFuncletBodies(Related);
  const HighFunc *Attached = nullptr;
  for (const HighFunc &Func : Related)
    if (Func.Entry == FuncEntry) {
      Attached = &Func;
      break;
    }
  if (!Attached)
    Attached = HF;

  // Bind edits to the attached value graph while its statements are owned
  // here. The plain-C unit takes ownership of those statements below.
  std::string VariableSnapshot =
      SourceMap || !S->SourceOptions.VariableTypes.empty() ||
              !S->SourceOptions.VariableEdits.empty()
          ? variableCallProfile(
                highVariableSnapshot(*Attached, S->SourceOptions.Symbolic),
                S->SourceOptions)
          : std::string();
  std::vector<HighFunc> Single;
  if (PlainC) {
    // The plain-C view keeps every related function (e.g. C++ catch funclets)
    // except termination handlers and filters gathered only to fill a clause.
    if (!SEHFuncletSources.empty())
      std::erase_if(Related, [&](const HighFunc &Func) {
        return SEHFuncletSources.count(Func.Entry);
      });
    Single = std::move(Related);
  } else
    Single.push_back(*Attached);
  std::string Out;
  llvm::raw_string_ostream OS(Out);

  CEmitterOptions Opts;
  Opts.PrecallMemory = S->SourceOptions.PrecallMemory;
  Opts.PrecallEntry = FuncEntry;
  if (!S->PipeResult.CallArgumentTransfers.get().empty())
    Opts.ArgumentTransfers = &S->PipeResult.CallArgumentTransfers.get();
  // The view calls its filters and does not print them: their form says
  // whether a call passes the frame, as it does in the whole image's unit.
  for (va_t Entry : SEHFuncletSources)
    if (const HighFunc *Funclet = handlerAt(Entry))
      Opts.KnownCallees.push_back(Funclet);
  // The analysis's observations of every function. A specialization or an
  // edit gives the view its own; the view reads the rest in place, as a whole
  // image's run holds millions.
  const HighSourceMap *Sources = &S->PipeResult.HighSources;
  HighSourceMap EditedSources;
  std::map<std::string, va_t> SourceBodyOrigins;
  if (!S->UsingAnalystCallContracts &&
      supportsSourceCallSpecialization(S->Img, S->PipeResult,
                                       S->SourceOptions) &&
      hasUnavailableSourceStackCall(Single, &S->PipeResult)) {
    // Optional source recovery must not replace the HighC view's error state
    // if the LLVM proof cannot admit this particular body.
    llvm::SaveAndRestore<std::string> ErrorScope(S->LastError);
    if (const auto *Prepared =
            S->ensureFunctionLlvmModule(FuncEntry, false, true);
        Prepared && Prepared->PreparedHigh) {
      PipelineOptions AnalysisOptions;
      S->applyAnalysisOptions(AnalysisOptions);
      AnalysisOptions.AnalysisCache = &S->analysisCache();
      SourceInlineHighView Original{Single, *Sources, {}};
      auto Specialized = projectSpecializedHighSourceCalls(
          S->Img, *Prepared->PreparedHigh, AnalysisOptions, S->decompileDebug(),
          Original);
      if (Specialized) {
        Single = std::move(Specialized->Functions);
        EditedSources = std::move(Specialized->Sources);
        Sources = &EditedSources;
        SourceBodyOrigins = std::move(Specialized->BodyOrigins);
      }
    }
  }
  Opts.SourceBodyOrigins = &SourceBodyOrigins;
  bool EditFailed = false;
  for (const auto &Edit : S->SourceOptions.VariableEdits) {
    SourceVariableEditResult Status;
    if (EditFailed || VariableSnapshot.empty() ||
        Edit.Snapshot != VariableSnapshot) {
      Status.Refusal = "The source analysis or an earlier association changed; "
                       "reset or reapply the association";
    } else {
      auto Current =
          std::find_if(Single.begin(), Single.end(),
                       [&](const HighFunc &F) { return F.Entry == FuncEntry; });
      auto Changed = editHighVariable(
          *Current, *Sources,
          {Edit.Kind == "map" ? HighVariableEdit::Map : HighVariableEdit::Split,
           Edit.From, Edit.To});
      Status.Refusal = Changed.Refusal;
      if (Changed) {
        *Current = std::move(Changed.Function);
        for (const auto &Observation : *Sources)
          if (Observation.Function != FuncEntry)
            Changed.Sources.push_back(Observation);
        EditedSources = std::move(Changed.Sources);
        Sources = &EditedSources;
        Status.Applied = true;
        Status.Outputs = std::move(Changed.Outputs);
        VariableSnapshot = editedVariableSnapshot(VariableSnapshot, Edit);
      }
    }
    EditFailed |= !Status.Applied;
    if (SourceMap)
      SourceMap->VariableEditResults.push_back(std::move(Status));
  }
  if (SourceMap)
    SourceMap->VariableSnapshot = VariableSnapshot;
  const SourceVariableTypes VariableTypes =
      sourceVariableTypes(*S, FuncEntry, VariableSnapshot,
                          SourceMap ? &SourceMap->StaleVariableTypes : nullptr);
  Opts.VariableTypes = &VariableTypes;
  std::map<int64_t, CEmitterOptions::FrameVariable> FrameVariables;
  for (const auto &V : S->SourceOptions.StackFrame.Variables) {
    std::string Error;
    auto Type = V.Type.empty()
                    ? NdType::makeInt(V.Bytes)
                    : parseSourceVariableType(*S, V.Type, V.Bytes, Error);
    if (!Type)
      throw std::invalid_argument(Error);
    FrameVariables[V.Offset] = {V.Name, Type};
  }
  Opts.FrameVariables = &FrameVariables;
  Opts.StructuredExceptionSyntax = !PlainC;
  // Both the C listing and the source dialects read the loaded image.
  // Standalone export still needs storage of known extent.
  Opts.AllowMappedImageReferences = Route == Session::SourceRoute::ImageViewC ||
                                    Route == Session::SourceRoute::HighC;
  applyBufferAccess(Opts, *S, FuncEntry, Route);
  Opts.TheArch = S->Img.Arch;
  Opts.Format = S->Img.abiFormat();
  Opts.Image = &S->Img;
  Opts.UserNames = &S->Renames;
  Opts.UserNameReads = &S->UserReads;
  std::optional<const DataAccessWidths *> AccessWidths;
  Opts.ReadAccessWidths = deferredAccessWidths(*S, AccessWidths);
  Opts.ReadLinkedObjects = [S]() -> decltype(auto) {
    return S->linkedObjects();
  };
  if (SourceMap) {
    SourceMap->Recognitions = &S->PipeResult.LibraryRecognitions;
    SourceMap->HighSources = Sources;
    Opts.SourceMap = SourceMap;
  }
  DebugContext *Debug = S->decompileDebug();
  // The program's records, as its local types define them, which the
  // source map keeps for another language's spelling of the unit.
  if (SourceMap)
    SourceMap->LocalTypes.reset();
  if (const LocalTypesDebugContext *Local = S->LocalTypesDbg.get();
      Local && Debug == Local && holdsLocalTypes(*Local)) {
    Opts.RecordTypeName = [Local](llvm::StringRef Name) {
      return Local->cTypeName(Name);
    };
    Opts.RecordSourceName = [Local](llvm::StringRef Name) {
      return Local->sourceTypeName(Name);
    };
    Opts.RecordDefinitions = [Local,
                              SourceMap](const std::vector<TypeRef> &Records) {
      CRecordDefinitions Definitions = Local->definitions(Records);
      if (SourceMap && !Definitions.Text.empty())
        SourceMap->LocalTypes = CSourceLocalTypes{
            Definitions.Text, Definitions.Types, Definitions.DeclaredTypes,
            Definitions.HeaderTypes};
      return Definitions;
    };
  }
  // The support files the function calls into, named after it: a note
  // before it would move every position the source map records.
  std::set<std::string> SupportFiles;
  Opts.SupportFiles = &SupportFiles;
  try {
    S->cEmitter().emit(Single, OS, Opts, Debug);
    OS << supportNote(SupportFiles) << callableNote(S->Img, {FuncEntry});
    if (SourceMap)
      validateSourceStackBindings(S->SourceOptions.StackFrame, *SourceMap,
                                  FuncEntry, "HighC");
    if (SourceMap)
      SourceMap->HighSources = nullptr;
    if (SourceMap)
      noteUnboundVariableTypes(*SourceMap, VariableTypes, FuncEntry);
  } catch (const std::exception &Error) {
    S->setError(emissionFailure(Error));
    return dupStr(std::string());
  }

  return keptSource(*S, FuncEntry, Route, std::move(Out), SourceMap);
}

const char *neverd_decompile(neverd_session_t Sess, neverd_va_t FuncEntry) {
  return decompileHighC(Sess, FuncEntry, nullptr, Session::SourceRoute::PlainC);
}

const char *neverd_decompile_image_view(neverd_session_t Sess,
                                        neverd_va_t FuncEntry) {
  return decompileHighC(Sess, FuncEntry, nullptr,
                        Session::SourceRoute::ImageViewC);
}

const char *neverd_computed_strings_json(neverd_session_t Sess,
                                         neverd_va_t FuncEntry) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  if (S->Img.Arch != Arch::X64 && S->Img.Arch != Arch::AArch64) {
    S->setError("computed string observations require x64 or AArch64");
    return nullptr;
  }
  try {
    if (!prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/false))
      return nullptr;
    const auto Function =
        llvm::find_if(S->PipeResult.MedFuncs,
                      [&](const MedFunc &F) { return F.Entry == FuncEntry; });
    if (Function == S->PipeResult.MedFuncs.end()) {
      S->setError("no analyzed function at " + vaHex(FuncEntry));
      return nullptr;
    }
    strings::ScanOptions Options;
    Options.MinLength = 1;
    llvm::json::Array Rows;
    for (const auto &Value : Function->ImageBytes.Values) {
      const auto Text = strings::scanAt(Value.Bytes, Options);
      if (!Text)
        continue;
      llvm::json::Array Inputs, Registers;
      for (const auto &Input : Value.Inputs)
        Inputs.push_back(
            llvm::json::Object{{"address", vaHex(Input.Address)},
                               {"initializer", vaHex(Input.Initializer)},
                               {"value", static_cast<int64_t>(Input.Value)}});
      for (const auto &Input : Value.EntryRegisters)
        Registers.push_back(
            llvm::json::Object{{"offset", vaHex(Input.Offset)},
                               {"bytes", static_cast<int64_t>(Input.Bytes)},
                               {"value", vaHex(Input.Value)}});
      Rows.push_back(llvm::json::Object{
          {"block", vaHex(Value.Block)},
          {"instruction", vaHex(Value.Instruction)},
          {"address", vaHex(Value.Address)},
          {"encoding", strings::encodingName(Text->Kind)},
          {"text", Text->Text},
          {"bytes", llvm::toHex(Value.Bytes, /*LowerCase=*/true)},
          {"inputs", std::move(Inputs)},
          {"entry_registers", std::move(Registers)}});
    }
    return dupStr(jsonToString(
        llvm::json::Object{{"function", vaHex(FuncEntry)},
                           {"complete", Function->ImageBytes.Complete},
                           {"strings", std::move(Rows)}}));
  } catch (const std::exception &Error) {
    S->setError(Error.what());
  } catch (...) {
    S->setError("unexpected computed string query failure");
  }
  return nullptr;
}

const char *neverd_decompile_llvm(neverd_session_t Sess,
                                  neverd_va_t FuncEntry) {
  return neverd_decompile_llvm_ex(Sess, FuncEntry, 0);
}

static const char *decompileLlvmC(neverd_session_t Sess, neverd_va_t FuncEntry,
                                  int NoOpt, CSourceMap *SourceMap) {
  if (auto *S = toSession(Sess); S && S->Processor) {
    if (!prepareProcessorView(*S, FuncEntry, "llvmc"))
      return dupStr(std::string());
    return cachedSource(*S, FuncEntry, Session::SourceRoute::LLVMC, SourceMap);
  }
  if (!prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/false))
    return dupStr(std::string());
  auto *S = toSession(Sess);

  if (S->PipeResult.EVM) {
    S->setError("LLVM-to-C route is not supported for EVM; use the "
                "dedicated C backend");
    return dupStr(std::string());
  }
  if (S->PipeResult.SBF) {
    S->setError("LLVM-to-C route is not supported for SBF; use the "
                "dedicated C or Rust backend");
    return dupStr(std::string());
  }

  const auto Route =
      NoOpt ? Session::SourceRoute::LLVMCNoOpt : Session::SourceRoute::LLVMC;
  if (const char *Cached = cachedSource(*S, FuncEntry, Route, SourceMap))
    return Cached;

  const auto *Native = S->ensureFunctionLlvmModule(
      FuncEntry, NoOpt != 0, /*OriginalImageStorage=*/true,
      /*NeedSourceMap=*/SourceMap != nullptr);
  if (!Native)
    return dupStr(std::string());
  llvm::Function *LF = S->findNativeLlvmFunction(*Native->Module, FuncEntry);
  if (!LF)
    return dupStr(std::string());

  std::string Out;
  llvm::raw_string_ostream OS(Out);
  CEmitterOptions Opts;
  Opts.PrecallMemory = S->SourceOptions.PrecallMemory;
  Opts.PrecallEntry = FuncEntry;
  if (!S->PipeResult.CallArgumentTransfers.get().empty())
    Opts.ArgumentTransfers = &S->PipeResult.CallArgumentTransfers.get();
  std::string VariableIR;
  llvm::raw_string_ostream VariableOS(VariableIR);
  std::string VariableSnapshot;
  if (SourceMap || !S->SourceOptions.VariableTypes.empty() ||
      !S->SourceOptions.VariableEdits.empty()) {
    LF->print(VariableOS);
    VariableOS << FuncEntry << ':' << S->SourceOptions.Symbolic << ':'
               << static_cast<unsigned>(S->SourceOptions.LLVM) << ':'
               << S->SourceOptions.Passes << ':'
               << S->SourceOptions.RecoverControlFlow;
    VariableSnapshot = variableCallProfile(sourceVariableSnapshot(VariableIR),
                                           S->SourceOptions);
  }
  Opts.VariableSnapshot = VariableSnapshot;
  std::vector<SourceVariableEdit> VariableEdits =
      S->SourceOptions.VariableEdits;
  for (auto &Edit : VariableEdits) {
    Edit.AfterSnapshot = editedVariableSnapshot(VariableSnapshot, Edit);
    VariableSnapshot = Edit.AfterSnapshot;
  }
  Opts.VariableEdits = &VariableEdits;
  if (S->UsingAnalystCallContracts && S->CallVariant)
    Opts.CallTypes = &S->CallVariant->Hints;
  if (SourceMap)
    SourceMap->VariableSnapshot = Opts.VariableSnapshot;
  const SourceVariableTypes VariableTypes =
      sourceVariableTypes(*S, FuncEntry, VariableSnapshot,
                          SourceMap ? &SourceMap->StaleVariableTypes : nullptr);
  Opts.VariableTypes = &VariableTypes;
  std::map<int64_t, CEmitterOptions::FrameVariable> FrameVariables;
  for (const auto &V : S->SourceOptions.StackFrame.Variables) {
    std::string Error;
    auto Type = V.Type.empty()
                    ? NdType::makeInt(V.Bytes)
                    : parseSourceVariableType(*S, V.Type, V.Bytes, Error);
    if (!Type)
      throw std::invalid_argument(Error);
    FrameVariables[V.Offset] = {V.Name, Type};
  }
  Opts.FrameVariables = &FrameVariables;
  Opts.TheArch = S->Img.Arch;
  Opts.Format = S->Img.abiFormat();
  Opts.UserNames = &S->Renames;
  Opts.UserNameReads = &S->UserReads;
  std::optional<const DataAccessWidths *> AccessWidths;
  Opts.ReadAccessWidths = deferredAccessWidths(*S, AccessWidths);
  Opts.ReadLinkedObjects = [S]() -> decltype(auto) {
    return S->linkedObjects();
  };
  Opts.LLVMSources = Native->Sources.get();
  applyBufferAccess(Opts, *S, FuncEntry, Route);
  if (SourceMap) {
    SourceMap->Recognitions = &S->PipeResult.LibraryRecognitions;
    Opts.SourceMap = SourceMap;
  }
  DebugContext *Debug = S->decompileDebug();
  // The program's records, as its local types define them.
  if (const LocalTypesDebugContext *Local = S->LocalTypesDbg.get();
      Local && Debug == Local && holdsLocalTypes(*Local)) {
    Opts.RecordTypeName = [Local](llvm::StringRef Name) {
      return Local->cTypeName(Name);
    };
    Opts.RecordSourceName = [Local](llvm::StringRef Name) {
      return Local->sourceTypeName(Name);
    };
    Opts.RecordDefinitions = [Local,
                              SourceMap](const std::vector<TypeRef> &Records) {
      CRecordDefinitions Definitions = Local->definitions(Records);
      if (SourceMap && !Definitions.Text.empty())
        SourceMap->LocalTypes = CSourceLocalTypes{
            Definitions.Text, Definitions.Types, Definitions.DeclaredTypes,
            Definitions.HeaderTypes};
      return Definitions;
    };
  }
  std::set<std::string> SupportFiles;
  Opts.SupportFiles = &SupportFiles;
  try {
    LLVMCEmitter Emitter;
    // IR the verifier rejects has no C; the function's source is not empty.
    if (!Emitter.emit(*Native->Module, OS, Opts, Debug, &S->Img, LF))
      throw std::runtime_error("LLVM IR failed verification");
    OS << supportNote(SupportFiles) << callableNote(S->Img, {FuncEntry});
    if (SourceMap)
      validateSourceStackBindings(S->SourceOptions.StackFrame, *SourceMap,
                                  FuncEntry, "LLVM C");
    if (SourceMap)
      noteUnboundVariableTypes(*SourceMap, VariableTypes, FuncEntry);
  } catch (const std::exception &Error) {
    S->setError(emissionFailure(Error));
    return dupStr(std::string());
  }
  return keptSource(*S, FuncEntry, Route, std::move(Out), SourceMap);
}

const char *neverd_decompile_llvm_ex(neverd_session_t Sess,
                                     neverd_va_t FuncEntry, int NoOpt) {
  return decompileLlvmC(Sess, FuncEntry, NoOpt, nullptr);
}

namespace {

/// The symbol naming the function at \p Entry, or empty for a function the
/// image does not name.
llvm::StringRef functionSymbol(const BinaryImage &Img, va_t Entry) {
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.Addr == Entry && Sym.IsFunc && !Sym.Name.empty() &&
        !llvm::StringRef(Sym.Name).starts_with(kAutoFuncPrefix))
      return Sym.Name;
  return {};
}

/// The language a source view of \p Entry reads in: the one \p Stage
/// names, or for `source` the function's own; none for a language the image
/// is not offered in.
std::optional<SourceDialect> viewDialect(const Session &S, va_t Entry,
                                         llvm::StringRef Stage) {
  const LanguageRuntimeInfo &Language = S.Img.ExceptionMetadata.Runtime;
  // The runtime whose personality dispatches this function's handlers.
  SourceLanguageRuntime Handler = SourceLanguageRuntime::Unknown;
  if (const ExceptionFunction *EH =
          S.Img.ExceptionMetadata.findFunctionEntry(Entry))
    Handler = getPersonalityRuntime(EH->Personality);
  if (Stage == "source") {
    const llvm::StringRef Symbol = functionSymbol(S.Img, Entry);
    return sourceDialectOfFunction(Symbol, !Symbol.empty(), Language, Handler);
  }
  const SourceDialect Dialect =
      sourceDialectFromKey(Stage).value_or(SourceDialect::C);
  if (!llvm::is_contained(offeredSourceDialects(Language), Dialect) &&
      dialectOfRuntime(Handler) != Dialect)
    return std::nullopt;
  return Dialect;
}

/// Why \p Dialect is not offered for an image: the languages it reads in.
std::string unofferedDialectReason(SourceDialect Dialect,
                                   const LanguageRuntimeInfo &Language) {
  std::string Offered;
  const std::vector<SourceDialect> Dialects = offeredSourceDialects(Language);
  for (size_t I = 0; I < Dialects.size(); ++I)
    Offered += (I == 0                     ? ""
                : I + 1 == Dialects.size() ? " and "
                                           : ", ") +
               sourceDialectDisplayName(Dialects[I]).str();
  return (sourceDialectDisplayName(Dialect) + " pseudocode is offered for " +
          sourceDialectDisplayName(Dialect) +
          " programs; this program's reads in " + Offered)
      .str();
}

/// The local types \p Original, a HighC unit, defines (\p Held, as
/// CSourceMap::LocalTypes keeps them) as \p Dialect, Rust or Go, defines
/// them, from the library of \p Local they were rendered from, and how its
/// code reaches their members; none when the text holds no definitions, or
/// not once.
std::optional<SourceDialectLocalTypes>
dialectLocalTypes(const LocalTypesDebugContext *Local, llvm::StringRef Original,
                  const std::optional<CSourceLocalTypes> &Held,
                  SourceDialect Dialect) {
  if (!Held || !Local)
    return std::nullopt;
  const size_t At = Original.find(Held->Text);
  if (At == llvm::StringRef::npos ||
      Original.find(Held->Text, At + 1) != llvm::StringRef::npos)
    return std::nullopt;
  const types::TypeLibrary &Library = Local->library();
  const auto found = [&](const std::vector<std::string> &Names) {
    std::vector<const types::LocalType *> Types;
    for (const std::string &Name : Names)
      if (const types::LocalType *Type = Library.find(Name))
        Types.push_back(Type);
    return Types;
  };
  types::RenderOptions Render;
  Render.Lang = Dialect == SourceDialect::Rust ? types::Language::Rust
                                               : types::Language::Go;
  // As the C does: exact widths, with the checks of every layout.
  Render.Spelling = types::BuiltinSpelling::Portable;
  Render.Asserts = true;
  const types::EmbeddedSource Embedded = types::renderEmbeddedSource(
      Library, found(Held->Types), found(Held->DeclaredTypes), Render);
  SourceDialectLocalTypes Result;
  Result.CBegin = At;
  Result.CEnd = At + Held->Text.size();
  Result.Text = Embedded.Text;
  for (const auto &[Record, Members] : Embedded.Members) {
    auto &Paths = Result.Members[Record];
    for (const auto &[Name, Path] : Members) {
      SourceDialectLocalTypes::Path &To = Paths[Name];
      for (const types::MemberPath::Hop &Hop : Path.Hops)
        To.Hops.push_back({Hop.Name, Hop.Accessor});
      To.Getter = Path.Getter;
      To.Setter = Path.Setter;
    }
  }
  for (const std::string &Name : Held->DeclaredTypes)
    Result.Opaque.insert(Name);
  return Result;
}

/// \p Entry's HighC source spelled in \p Dialect, with its library regions
/// and definition moved to the spelled text, kept with the C it spells.
const Session::FunctionSource &dialectSource(neverd_session_t Sess, va_t Entry,
                                             SourceDialect Dialect) {
  auto &S = *toSession(Sess);
  const auto Route = Dialect == SourceDialect::Cpp ? Session::SourceRoute::Cpp
                     : Dialect == SourceDialect::Rust
                         ? Session::SourceRoute::Rust
                         : Session::SourceRoute::Go;
  if (const auto *Cached = S.findFunctionSource(Entry, Route);
      Cached && Cached->Map)
    return *Cached;
  CSourceMap Map;
  const char *Raw =
      decompileHighC(Sess, Entry, &Map, Session::SourceRoute::HighC);
  std::unique_ptr<const char, decltype(&neverd_free_string)> Owned(
      Raw, neverd_free_string);
  if (!Raw || !S.LastError.empty())
    throw std::runtime_error(S.LastError.empty() ? "source emission failed"
                                                 : S.LastError);
  SourceDialectOptions Options;
  Options.Dialect = Dialect;
  Options.TheArch = S.Img.Arch;
  Options.Format = S.Img.abiFormat();
  Options.Names = Map.Names;
  if (S.LocalTypesDbg)
    Options.Types = &S.LocalTypesDbg->library();
  if (Map.LocalTypes)
    Options.HeaderTypes = Map.LocalTypes->HeaderTypes;
  const llvm::StringRef Original(Raw);
  if (Dialect == SourceDialect::Rust || Dialect == SourceDialect::Go)
    Options.LocalTypes = dialectLocalTypes(S.LocalTypesDbg.get(), Original,
                                           Map.LocalTypes, Dialect);
  SourceDialectText Spelled = spellInDialect(Original, Options);
  for (CSourceRegion &Region : Map.Regions) {
    std::vector<CSourceSpan> Spans;
    for (const CSourceSpan &Span : Region.Spans)
      if (auto Moved = Spelled.map(Span.Begin, Span.End))
        Spans.push_back({Moved->first, Moved->second});
    // A region the spelling does not keep whole is not folded.
    if (Spans.size() != Region.Spans.size())
      Region.Mapped = false;
    Region.Spans = std::move(Spans);
  }
  std::vector<CSourceDefinition> Definitions;
  for (const CSourceDefinition &Definition : Map.Definitions)
    if (auto Moved = Spelled.mapOffset(Definition.Begin))
      Definitions.push_back({Definition.Entry, *Moved});
  Map.Definitions = std::move(Definitions);
  std::vector<CSourceAnchor> Anchors;
  for (const auto &Anchor : Map.Anchors)
    if (auto Moved =
            Spelled.mapExact(Original, Anchor.Span.Begin, Anchor.Span.End))
      Anchors.push_back(
          {Anchor.Function, {Moved->first, Moved->second}, Anchor.Occurrences});
  Map.Anchors = std::move(Anchors);
  S.rememberFunctionSource(Entry, Route, std::move(Spelled.Text), &Map);
  Session::FunctionSource &Kept = *S.findFunctionSource(Entry, Route);
  Kept.Unread = std::move(Spelled.Unread);
  Kept.Names = std::move(Spelled.Names);
  return Kept;
}

static void writeCallSites(llvm::json::OStream &J, const LowFunc *Low,
                           llvm::StringRef Snapshot, bool Slim = false) {
  J.attribute("call_snapshot", Snapshot);
  J.attributeArray("source_calls", [&] {
    if (Slim || !Low)
      return;
    size_t Count = 0;
    for (const auto &Block : Low->Blocks)
      for (const auto &Op : Block.Ops)
        if (const auto Site = sourceCallOccurrenceKey(Op);
            Site &&
            ++Count <=
                ::neverd::sdk::kNeverDCAPIDecompileWriteSourcePageCountLimit)
          J.object([&] {
            J.attribute("id", sourceCallId(*Site));
            J.attribute("instruction", vaHex(Site->Instruction));
            J.attribute("sequence", Site->Sequence);
            J.attribute("indirect", Site->Opcode == NdOp::INDIR_CALL);
            if (Site->StaticTarget)
              J.attribute("target", vaHex(*Site->StaticTarget));
          });
  });
}

llvm::StringRef objectKind(SourceFrameObject::Kind K) {
  using Kind = SourceFrameObject::Kind;
  switch (K) {
  case Kind::Handle:
    return "handle";
  case Kind::UnicodeString:
    return "unicode";
  case Kind::WideBuffer:
    return "wide";
  case Kind::WideView:
    return "wide_view";
  case Kind::PointerOutput:
    return "pointer_output";
  case Kind::LinuxX64Stat:
    return "linux_x64_stat";
  case Kind::ByteOutput:
    return "byte_output";
  case Kind::Word:
    return "word";
  }
  llvm_unreachable("unknown source frame object");
}

// On Win64, all-zero ordinary pointers can be assigned 0. Use the actual
// natural layout of the emitted local definition, not display paths. Even
// adjacent names need not cover adjacent bytes.
std::vector<std::string> zeroPointers(const Session &S, const CSourceMap &Map,
                                      const CSourceFrameZero &Zero) {
  if (!Zero.Owner || !S.LocalTypesDbg || !Map.LocalTypes ||
      S.Img.Arch != Arch::X64 || S.Img.Format != BinaryFormat::COFF ||
      Zero.Bytes < 16 || Zero.Bytes % 8)
    return {};
  const auto &Owner = *Zero.Owner;
  if (!llvm::is_contained(Map.LocalTypes->Types, Owner.Type))
    return {};
  auto Names =
      sourcePointerFields(S.LocalTypesDbg->library(), Owner.Type, Owner.Bytes,
                          Zero.Offset - Owner.Offset, Zero.Bytes);
  if (llvm::any_of(Names, [](const std::string &Name) {
        return canonicalizeCProjectionIdentifier(Name, "field") != Name;
      }))
    return {};
  return Names;
}

// A source spelling is not provenance. Intersect the original stores with
// the optimized intrinsic spans and keep the original UTF-8 coordinates.
void writeFrameViews(llvm::json::OStream &J, const MedFunc &Func,
                     const Session &S, const CSourceMap &Map,
                     llvm::ArrayRef<SourceFrameObject> Objects) {
  if (Objects.empty() && Map.FrameZeros.empty())
    return;
  const auto Bytes = Objects.empty()
                         ? Map.FrameZeros.front().RecordBytes
                         : uint64_t(Func.ObjectRegions->Regions.front().End -
                                    Func.ObjectRegions->Regions.front().Begin);
  llvm::SmallVector<const CSourceFrameZero *, 2> Zeros;
  if (!Map.FrameZeros.empty()) {
    const auto Runs = sourceFrameZeroRuns(Func, S.Img, Bytes);
    for (const auto &Zero : Map.FrameZeros) {
      const auto It = Runs.find(Zero.Offset);
      if (Zero.Function == Func.Entry && Zero.RecordBytes == Bytes &&
          It != Runs.end() && It->second == Zero.Bytes)
        Zeros.push_back(&Zero);
    }
  }
  if (Objects.empty() && Zeros.empty())
    return;
  J.attributeObject("frame_views", [&] {
    J.attribute("bytes", Bytes);
    if (!Objects.empty() && Objects.back().FollowingGuard)
      J.attributeObject("following_guard", [&] {
        J.attribute("stack_offset", *Objects.back().FollowingGuard);
        J.attribute("bytes", S.Img.getPointerSize());
      });
    J.attributeArray("objects", [&] {
      for (const auto &Object : Objects)
        J.object([&] {
          J.attribute("kind", objectKind(Object.Type));
          J.attribute("offset", Object.Offset);
        });
    });
    J.attributeArray("zeros", [&] {
      for (const auto *Zero : Zeros)
        J.object([&] {
          J.attribute("begin", Zero->Span.Begin);
          J.attribute("end", Zero->Span.End);
          J.attribute("offset", Zero->Offset);
          J.attribute("bytes", Zero->Bytes);
          if (const auto Pointers = zeroPointers(S, Map, *Zero);
              !Pointers.empty()) {
            J.attribute("slot", Zero->Owner->Slot);
            J.attribute("record", Zero->Owner->Type);
            J.attributeArray("pointers", [&] {
              for (const auto &Name : Pointers)
                J.value(Name);
            });
          }
        });
    });
  });
}

/// Both C pages read the same settled source IR. Do not request another
/// decompilation, use a declaration for a missing body or change the map.
void writeFrameProof(llvm::json::OStream &J, const Session &S,
                     const Session::FunctionSource &Source,
                     const LowFunc *Low) {
  if (!frameBufferView(Source.Route, Source.Options) || !completeFrameBody(Low))
    return;
  const auto *Func = S.findMedFunc(Low->Entry);
  if (!Func)
    return;
  const auto Lookup = [&](va_t Target) -> const MedFunc * {
    if (S.PipeResult.CallPrototypeArguments.count(Target))
      return nullptr;
    if (const auto *Body = S.findMedFunc(Target))
      return completeFrameBody(S.findLowFunc(Target)) ? Body : nullptr;
    const auto &Omitted = S.PipeResult.OmittedCallees;
    if (Omitted && Omitted->SourceOriginalBlocks.count(Target))
      for (const auto &Body : Omitted->Bodies)
        if (Body->Entry == Target)
          return Body.get();
    return nullptr;
  };
  auto Objects =
      sourceFrameObjects(*Func, S.Img, S.PipeResult.CallUserPrototypes.get());
  std::optional<SourceFrameSuffix> Suffix;
  std::optional<SourceFrameAlignment> Whole;
  if (!Func->CallInfos.empty()) {
    Suffix = sourceFrameSuffix(*Func, S.Img, Lookup);
    if (!Suffix && llvm::StringRef(Source.Text).contains("_Alignas("))
      Whole = sourceFrameAlignment(*Func, S.Img, Lookup,
                                   Objects.empty() ? &Objects : nullptr);
  }
  writeFrameViews(J, *Func, S, *Source.Map, Objects);
  if (Suffix) {
    J.attributeObject("frame_suffix", [&] {
      J.attribute("bytes", Suffix->Bytes);
      J.attribute("scalar_bytes", Suffix->ScalarBytes);
      J.attribute("offset", Suffix->Offset);
      if (Suffix->Alignment)
        J.attribute("alignment", Suffix->Alignment);
    });
    return;
  }
  if (Whole)
    J.attributeObject("frame_alignment", [&] {
      J.attribute("bytes", Whole->Bytes);
      J.attribute("alignment", Whole->Alignment);
      if (Whole->ElementBytes)
        J.attribute("element_bytes", Whole->ElementBytes);
    });
}

/// Index an emitted source once. Paging must not scan all lines, copy all
/// anchors, or serialize every variable again for each requested viewport.
std::shared_ptr<const SourceFunctionView>
sourceFunctionView(Session &S, va_t Entry,
                   const Session::FunctionSource &Source,
                   llvm::ArrayRef<std::pair<size_t, va_t>> PartialRows = {}) {
  const CSourceMap &Map = *Source.Map;
  auto View = std::make_shared<SourceFunctionView>();
  llvm::StringRef Full(Source.Text);
  if (!llvm::json::isUTF8(Full))
    throw std::runtime_error("source view is not valid UTF-8");
  // Use the same canonical LowIR instruction/sequence gate as Low/Med pages.
  // Neither a HighStmt address nor a surviving LLVM handle alone proves that
  // the address is an original instruction boundary in this function.
  const LowFunc *Low = S.findLowFunc(Entry);
  const auto Canonical = Low ? instructionOrigins(*Low, S.Processor.get())
                             : std::set<std::pair<va_t, int>>();
  std::vector<const CSourceAnchor *> Anchors;
  for (const auto &Anchor : Map.Anchors)
    if (Anchor.Function == Entry && Anchor.Span.Begin < Anchor.Span.End &&
        Anchor.Span.End <= Full.size() && !Anchor.Occurrences.empty() &&
        llvm::all_of(
            Anchor.Occurrences,
            [&](const auto &O) {
              return Canonical.contains({O.Address, O.Sequence});
            }))
      Anchors.push_back(&Anchor);
  std::stable_sort(Anchors.begin(), Anchors.end(),
                   [](const auto *A, const auto *B) {
                     return A->Span.Begin < B->Span.Begin;
                   });
  size_t NextAnchor = 0;
  std::vector<const CSourceAnchor *> ActiveAnchors;
  llvm::json::Array Regions;
  for (const auto &Region : Map.Regions) {
    const auto &Match = S.PipeResult.LibraryRecognitions[Region.Recognition];
    if (Match.Function != Entry)
      continue;
    std::string ID = vaHex(Entry) + ':' + Match.Pack + ':' + Match.Rule;
    if (Match.ResultOccurrence)
      ID += ':' + vaHex(Match.ResultOccurrence->Address) + '.' +
            std::to_string(Match.ResultOccurrence->Sequence);
    auto Item = libraryRecognitionJSON(Match);
    Item["id"] = ID;
    Item["function"] = vaHex(Entry);
    Item["foldable"] = Region.Mapped && Match.Isolated;
    Item["mapping_status"] = Region.Mapped ? "mapped" : "unknown";
    if (Match.Callee)
      Item["callee_identity"] = S.functionIdentity(*Match.Callee);
    llvm::json::Array Spans;
    for (const auto &Span : Region.Spans)
      Spans.push_back(
          llvm::json::Object{{"begin_byte", static_cast<int64_t>(Span.Begin)},
                             {"end_byte", static_cast<int64_t>(Span.End)}});
    Item["spans"] = std::move(Spans);
    Regions.push_back(std::move(Item));
  }
  size_t Start = 0;
  neverd::sdk::x86::InlineAssemblyView Assembly;
  while (Start < Full.size()) {
    const size_t Newline = Full.find('\n', Start);
    const size_t End =
        Newline == llvm::StringRef::npos ? Full.size() : Newline + 1;
    while (NextAnchor < Anchors.size() && Anchors[NextAnchor]->Span.Begin < End)
      ActiveAnchors.push_back(Anchors[NextAnchor++]);
    std::erase_if(ActiveAnchors, [Start](const auto *Anchor) {
      return Anchor->Span.End <= Start;
    });
    std::set<va_t> Origins;
    std::optional<va_t> Primary;
    // The instruction listing records its own physical rows. These are
    // navigation addresses only, never canonical LowIR occurrences.
    if (!PartialRows.empty() && PartialRows.front().first == Start) {
      Primary = PartialRows.front().second;
      PartialRows = PartialRows.drop_front();
    }
    size_t SmallestSpan = std::numeric_limits<size_t>::max();
    // A span's occurrences belong to the line that contains its first byte.
    // Copying them onto every later line makes one page's JSON larger than
    // the adapter accepts, and the pseudocode view then shows only that
    // error. Later lines of the same statement keep one navigation address,
    // from the smallest overlapping anchor.
    if (!Full.slice(Start, End).trim().empty())
      for (const auto *Anchor : ActiveAnchors)
        if (Anchor->Span.Begin < End && Start < Anchor->Span.End) {
          if (Anchor->Span.Begin >= Start)
            for (const auto &Origin : Anchor->Occurrences)
              Origins.insert(Origin.Address);
          const size_t Width = Anchor->Span.End - Anchor->Span.Begin;
          if (Width < SmallestSpan) {
            SmallestSpan = Width;
            Primary = Anchor->Occurrences.front().Address;
          }
        }
    const bool InstructionAnchor = Primary.has_value();
    for (const auto &Region : Map.Regions) {
      const auto &Match = S.PipeResult.LibraryRecognitions[Region.Recognition];
      if (Match.Function != Entry || !Region.Mapped)
        continue;
      for (const auto &Span : Region.Spans)
        if (Span.Begin >= Start && Span.Begin < End && Start < Span.End)
          for (const auto &Origin : Match.Occurrences)
            Origins.insert(Origin.Address);
    }
    std::vector<va_t> Addresses;
    if (Primary) {
      Addresses.push_back(*Primary);
      Origins.erase(*Primary);
    }
    Addresses.insert(Addresses.end(), Origins.begin(), Origins.end());
    // A single original instruction, not a region or one of several
    // origins surviving a fold. The raw source and its byte offsets stay
    // unchanged; only a pseudocode reader chooses a spelling.
    if (InstructionAnchor && Addresses.size() == 1 &&
        (S.Img.Arch == Arch::X86 || S.Img.Arch == Arch::X64))
      if (auto Spelling =
              Assembly.spell(S, *Primary, Full.slice(Start, End),
                             Source.Route == Session::SourceRoute::Partial))
        View->Assembly.emplace(View->Rows.size(), std::move(*Spelling));
    View->Rows.push_back({Start,
                          InstructionAnchor ? "instruction_anchor"
                          : Origins.empty() ? "unmapped"
                                            : "library_region",
                          std::move(Addresses)});
    Start = End;
  }
  const llvm::json::Value Identity(S.functionIdentity(Entry));
  // Both page sizes identify edits against the same original LowIR.
  const auto CallSnapshot = Low ? sourceCallSnapshot(*Low) : std::string();
  const auto Metadata = [&](bool Slim) {
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    Out.SetBuffered();
    llvm::json::OStream J(Out);
    J.object([&] {
      J.attribute("function_identity", Identity);
      J.attribute("variable_snapshot", Map.VariableSnapshot);
      if (!Slim)
        writeFrameProof(J, S, Source, Low);
      writeCallSites(J, Low, CallSnapshot, Slim);
      J.attributeArray("virtual_calls", [&] {
        for (const auto &Call : Map.VirtualCalls)
          if (Call.Function == Entry)
            J.object([&] {
              J.attribute("from", vaHex(Call.CallSite));
              J.attribute("to", vaHex(Call.Target));
              J.attribute("table", vaHex(Call.Table));
              J.attribute("slot", vaHex(Call.Slot));
              J.attribute("slot_offset", vaHex(Call.SlotOffset));
              J.attribute("symbol", Call.Symbol);
              J.attribute("receiver_type", Call.ReceiverType);
              J.attribute("resolution", "static_type");
            });
      });
      J.attributeArray("call_type_results", [&] {
        for (const auto &Status : S.CurrentCallResults)
          J.object([&] {
            J.attribute("id", Status.Id);
            J.attribute("applied", Status.Applied);
            J.attribute("refusal", Status.Refusal);
          });
      });
      J.attributeArray("variable_edit_results", [&] {
        for (const auto &Result : Map.VariableEditResults) {
          J.object([&] {
            J.attribute("applied", Result.Applied);
            J.attribute("refusal", Result.Refusal);
            J.attributeArray("outputs", [&] {
              for (const auto &Id : Result.Outputs)
                J.value(Id);
            });
          });
        }
      });
      J.attributeArray("source_variables", [&] {
        if (Slim)
          return;
        for (const auto &[Key, Variable] : Map.Variables) {
          if (Variable.Function != Entry)
            continue;
          J.object([&] {
            J.attribute("id", Variable.Id);
            J.attribute("name", Variable.Name);
            J.attribute("bytes", Variable.Bytes);
            if (SourceVariableTypes::compatible(Variable.Type, Variable.Bytes))
              J.attribute("type", declarationToC(Variable.Type, "", true));
            if (Variable.StackOffset)
              J.attribute("stack_offset", *Variable.StackOffset);
            J.attribute("parameter", Variable.Parameter);
            J.attribute("ambiguous", Variable.Ambiguous ||
                                         (Variable.Type &&
                                          !SourceVariableTypes::compatible(
                                              Variable.Type, Variable.Bytes)));
            J.attribute("floating", Variable.Type && Variable.Type->Kind ==
                                                         NdTypeKind::Float);
            if (Variable.Address)
              J.attribute("address", vaHex(Variable.Address));
          });
        }
      });
      J.attributeArray("stale_variable_types", [&] {
        for (const auto &Reason : Map.StaleVariableTypes)
          J.value(Reason);
      });
      // Emit function identities directly from the map, including names
      // known only to the debugger or the C projection. Keep the same
      // member order as the JSON object writer.
      J.attributeArray("identifier_symbols", [&] {
        if (Slim)
          return;
        for (const CSourceName &Name : Map.Names)
          if (Name.TheKind == CSourceName::Kind::Function && Name.Address)
            J.object([&] {
              J.attribute("address", vaHex(*Name.Address));
              J.attribute("identifier", llvm::StringRef(Name.Identifier));
              J.attribute("symbol", jsonSafeText(Name.Symbol));
            });
      });
      J.attributeArray("library_regions", [&] {
        if (!Slim)
          for (const auto &Region : Regions)
            J.value(Region);
      });
      const bool Partial = Source.Route == Session::SourceRoute::Partial;
      if (Partial)
        J.attribute("partial", true);
      J.attribute("mapping_status", Partial || !Anchors.empty()
                                        ? "instruction_anchors"
                                        : "library_regions");
      if (Map.Definitions.size() == 1) {
        const size_t Begin = Map.Definitions.front().Begin;
        if (Begin > 0 && Begin < Full.size() && Full[Begin - 1] == '\n')
          J.attribute("prelude",
                      llvm::json::Object{
                          {"lines", static_cast<int64_t>(
                                        Full.take_front(Begin).count('\n'))},
                          {"end_byte", static_cast<int64_t>(Begin)}});
      }
      J.attribute("provenance_complete", false);
      J.attribute(
          "recognition_budget_exhausted",
          S.PipeResult.LibraryRecognitionBudgetExhausted.contains(Entry));
      J.attribute("total_lines", static_cast<int64_t>(View->Rows.size()));
    });
    Out.flush();
    return Text;
  };
  View->FullMetadata = Metadata(false);
  if (View->FullMetadata.size() > static_cast<size_t>(kMaxSourcePageJSONBytes))
    std::string().swap(View->FullMetadata);
  View->SlimMetadata = Metadata(true);
  return View;
}

const PipelineFunctionAudit *partialSourceAudit(const Session &S, va_t Entry) {
  const auto &Audits = S.PipeResult.FunctionAudits;
  const auto Audit = llvm::find_if(
      Audits, [Entry](const auto &A) { return A.Entry == Entry; });
  if (Audit == Audits.end() ||
      Audit->Disposition != PipelineFunctionDisposition::RejectedIncomplete ||
      !Audit->UnprovenReturns.empty() ||
      (Audit->UnsupportedInstructions.empty() &&
       Audit->DecodeFailures.empty()) ||
      !S.SourceOptions.VariableEdits.empty() ||
      !S.SourceOptions.CallTypes.empty() ||
      !S.SourceOptions.VariableTypes.empty() ||
      !S.SourceOptions.StackFrame.Variables.empty())
    return nullptr;
  return &*Audit;
}

/// Only a local decode/lift refusal has an instruction view. An unknown
/// entry, a failed proof of a return, or a later emission error keeps its
/// own diagnostic. Do not cache a listing as editable or re-liftable C.
const Session::FunctionSource *partialSource(Session &S, va_t Entry) {
  constexpr auto Route = Session::SourceRoute::Partial;
  if (const auto *Cached = S.findFunctionSource(Entry, Route))
    return Cached;
  const auto *Audit = partialSourceAudit(S, Entry);
  if (!Audit)
    return nullptr;
  PartialSource Listing = renderPartialSource(S, *Audit);
  if (Listing.Text.empty())
    return nullptr;
  CSourceMap Map;
  S.rememberFunctionSource(Entry, Route, std::move(Listing.Text), &Map);
  auto *Source = S.findFunctionSource(Entry, Route);
  Source->View = sourceFunctionView(S, Entry, *Source, Listing.Rows);
  return Source;
}

const Session::FunctionSource *
sourceForView(neverd_session_t Sess, va_t Entry, llvm::StringRef Stage,
              std::optional<SourceDialect> &Dialect) {
  auto &S = *toSession(Sess);
  const Session::FunctionSource *Source = nullptr;
  // The automatic language view can still show a C listing when there
  // is no definition to translate into the program's source language.
  if (Stage == "source" && Dialect != SourceDialect::C &&
      !S.findHighFunc(Entry) && partialSource(S, Entry))
    Dialect = SourceDialect::C;
  if (Dialect && *Dialect != SourceDialect::C) {
    Source = &dialectSource(Sess, Entry, *Dialect);
  } else {
    const auto Route = Stage == "llvmc" ? Session::SourceRoute::LLVMC
                                        : Session::SourceRoute::ImageViewC;
    Source = S.findFunctionSource(Entry, Route);
    if (!Source)
      Source = S.findFunctionSource(Entry, Session::SourceRoute::Partial);
    if (!Source || !Source->Map) {
      CSourceMap Map;
      std::unique_ptr<const char, decltype(&neverd_free_string)> Owned(
          Stage == "llvmc" ? decompileLlvmC(Sess, Entry, 0, &Map)
                           : decompileHighC(Sess, Entry, &Map, Route),
          neverd_free_string);
      if (!Owned || !S.LastError.empty()) {
        Source = partialSource(S, Entry);
        if (!Source)
          throw std::runtime_error(
              S.LastError.empty() ? "source emission failed" : S.LastError);
        S.clearError();
      } else {
        Source = S.findFunctionSource(Entry, Route);
      }
    }
  }
  assert(Source && Source->Map && "successful native emission keeps its map");
  return Source;
}

void emitAssemblyView(neverd_session_t Sess, IRFunctionView &View,
                      const IRRowSink &Sink) {
  auto &S = *toSession(Sess);
  const auto Entry = View.Entry;
  (void)S.synchronizeFunctions();
  const auto Stage = View.Stage.starts_with("asm-c") ? "c" : "source";
  auto Dialect = viewDialect(S, Entry, Stage);
  std::optional<std::string> Signature;
  const auto *Audit = partialSourceAudit(S, Entry);
  if (!Audit && S.findHighFunc(Entry)) {
    const auto *Source = sourceForView(Sess, Entry, Stage, Dialect);
    Signature = printedSignature(Source->Text, Entry);
  } else if (Dialect == SourceDialect::C) {
    if (const auto Prototype = entryPrototype(S, Entry))
      Signature = llvm::StringRef(Prototype->PrototypeDeclaration)
                      .rtrim(" ;\n\t")
                      .str();
  }
  View.AssemblyLanguage = Dialect;
  View.Partial = Audit != nullptr;
  emitFunctionAssembly(
      S, Entry, *Dialect, View.Stage.ends_with("-att"), Signature.value_or(""),
      Audit, [&](llvm::StringRef Text, AssemblyRow Row) {
        IRRowOrigin Origin;
        if (Row.Address) {
          Origin.Kind = "instruction";
          Origin.Status = "instruction_anchor";
          Origin.Address = Row.Address;
        } else if (!Row.Label.empty()) {
          Origin.Kind = "label";
        }
        if (!Row.Label.empty())
          View.Labels.push_back(
              {View.Lines.size(), Row.Label.str(), Row.LabelAddress});
        Sink(Text, Origin);
      });
}

// A row repeats the same schema, status literals and object ID prefix.
// Keep variable text, including assembly spellings, on the JSON writer.
void writeSourceRow(llvm::json::OStream &J, const SourceFunctionView &View,
                    llvm::StringRef Prefix, size_t Line, bool Slim) {
  const auto &Row = View.Rows[Line];
  auto Addresses = llvm::ArrayRef(Row.Addresses);
  if (Slim && !Addresses.empty())
    Addresses = Addresses.take_front();
  J.rawValue([&](llvm::raw_ostream &OS) {
    OS << R"({"addresses":[)";
    for (auto [I, Address] : llvm::enumerate(Addresses)) {
      if (I)
        OS << ',';
      OS << '"';
      llvm::write_hex(OS, Address, llvm::HexPrintStyle::PrefixUpper);
      OS << '"';
    }
    OS << R"(],"kind":"source","line":)" << Line << R"(,"mapping_status":")"
       << Row.MappingStatus << R"(","object_id":")" << Prefix << Line << '"';
    if (!Slim && !View.Assembly.empty()) {
      const auto Asm = View.Assembly.find(Line);
      if (Asm != View.Assembly.end()) {
        OS << R"(,"x86_asm":)";
        llvm::json::OStream Code(OS);
        Code.object([&] {
          Code.attribute("source", Asm->second.Source);
          Code.attribute("intel", Asm->second.Intel);
          Code.attribute("att", Asm->second.ATT);
        });
      }
    }
    OS << '}';
  });
}

/// Return a bounded page from the kept source's physical row index. Function
/// metadata and span validation have the same lifetime as the emitted text.
const char *sourcePageJSON(neverd_session_t Sess, neverd_va_t Entry,
                           llvm::StringRef Stage, size_t Offset, size_t Limit,
                           std::optional<SourceDialect> Dialect) {
  auto &S = *toSession(Sess);
  assert((Stage == "llvmc" || Dialect) && "an unoffered view reached a page");
  if (!(S.Processor ? prepareProcessorView(S, Entry, Stage)
                    : prepareFunction(Sess, Entry, viewDepth(Stage))))
    throw std::runtime_error(S.LastError);
  (void)S.synchronizeFunctions();
  const auto *Source = sourceForView(Sess, Entry, Stage, Dialect);
  if (!Source->View)
    Source->View = sourceFunctionView(S, Entry, *Source);
  const SourceFunctionView &View = *Source->View;
  const llvm::StringRef Full(Source->Text);
  const size_t Total = View.Rows.size();
  const size_t Begin = std::min(Offset, Total);
  size_t End = Begin;
  const size_t ByteOffset =
      Begin < Total ? View.Rows[Begin].ByteOffset : Full.size();
  size_t PageEnd = ByteOffset;
  while (End < Total && End - Begin < Limit) {
    const size_t Next =
        End + 1 < Total ? View.Rows[End + 1].ByteOffset : Full.size();
    if (Next - ByteOffset > limits::kMaxViewPageBytes) {
      if (End == Begin)
        throw std::length_error("a source line exceeds the 2 MiB page budget");
      break;
    }
    PageEnd = Next;
    ++End;
  }
  const llvm::StringRef Text = Full.slice(ByteOffset, PageEnd);
  // Escape once per page. Each row appends only a decimal line number.
  const std::string Quoted =
      jsonToString((Stage + ":" + vaHex(Entry) + ":line:").str());
  const auto Prefix = llvm::StringRef(Quoted).drop_front().drop_back();
  std::string Body;
  auto emit = [&](bool Slim) {
    Body.clear();
    llvm::raw_string_ostream Out(Body);
    // A source row writes many small fields. Flush them together before
    // using the body length to select the full or slim representation.
    Out.SetBuffered();
    llvm::json::OStream J(Out);
    J.object([&] {
      J.attribute("address", vaHex(Entry));
      J.attribute("byte_offset", static_cast<int64_t>(ByteOffset));
      J.attribute("complete", End == Total);
      if (Dialect)
        J.attribute("dialect", sourceDialectKey(*Dialect));
      J.attribute("next_offset",
                  End == Total ? llvm::json::Value(nullptr)
                               : llvm::json::Value(static_cast<int64_t>(End)));
      J.attribute("offset", static_cast<int64_t>(Offset));
      J.attribute("representation", Stage);
      J.attributeArray("rows", [&] {
        for (size_t I = Begin; I < End; ++I)
          writeSourceRow(J, View, Prefix, I, Slim);
      });
      J.attribute("schema_version", 1);
      if (Dialect) {
        J.attributeArray("source_names", [&] {
          for (const auto &Name : Source->Names) {
            if (Name.End <= ByteOffset || Name.Begin >= PageEnd)
              continue;
            J.object([&] {
              J.attribute("begin_byte", static_cast<int64_t>(Name.Begin));
              J.attribute("end_byte", static_cast<int64_t>(Name.End));
              J.attribute("identifier", Name.Identifier);
              J.attribute("symbol", Name.Symbol);
              if (Name.Address)
                J.attribute("address", vaHex(*Name.Address));
            });
          }
        });
        J.attributeArray("unread", [&] {
          for (const auto &Reason : Source->Unread)
            J.value(Reason);
        });
      }
      J.attribute("text", Text);
    });
    Out.flush();
  };

  // The cached metadata and the body are JSON objects with disjoint keys.
  // Joining them replaces the two adjacent braces with a single comma.
  constexpr size_t AdapterBytes = kMaxSourcePageJSONBytes;
  llvm::StringRef Metadata = View.FullMetadata;
  const auto fits = [&] {
    return Metadata.size() <= AdapterBytes &&
           Body.size() - 1 <= AdapterBytes - Metadata.size();
  };
  if (!Metadata.empty())
    emit(false);
  if (Metadata.empty() || !fits()) {
    Metadata = View.SlimMetadata;
    emit(true);
    if (!fits())
      throw std::length_error("source view exceeds the UTF-8/32 MiB budget");
  }

  // Write directly into the caller's allocation. The body contributes
  // its terminating NUL in place of the opening brace we skip.
  auto *Page = static_cast<char *>(std::malloc(Metadata.size() + Body.size()));
  if (!Page)
    return nullptr;
  std::memcpy(Page, Metadata.data(), Metadata.size() - 1);
  Page[Metadata.size() - 1] = ',';
  std::memcpy(Page + Metadata.size(), Body.c_str() + 1, Body.size());
  return Page;
}

} // namespace

// ===--------------------------------------------------------------------===//
// Multi-stage IR
// ===--------------------------------------------------------------------===//

const char *neverd_ir_low(neverd_session_t Sess, neverd_va_t FuncEntry) {
  auto *S = toSession(Sess);
  S->clearError();

  if (!(S->Processor ? prepareProcessorView(*S, FuncEntry, "low")
                     : prepareFunction(Sess, FuncEntry, viewDepth("low"))))
    return dupStr(std::string());

  if (S->PipeResult.EVM)
    return dupStr(evm::dumpLowIR(S->PipeResult.EVM->Low));
  if (S->PipeResult.SBF)
    return dupStr(sbf::dumpLowIR(S->PipeResult.SBF->Low));

  const LowFunc *F = S->findLowFunc(FuncEntry);
  if (!F) {
    S->setError("function not found in LowIR");
    return dupStr(std::string());
  }

  std::string Out;
  emitLowView(*F, [&](llvm::StringRef Text, const IRRowOrigin &) {
    Out.append(Text.data(), Text.size());
  });

  return dupStr(Out);
}

const char *neverd_ir_med(neverd_session_t Sess, neverd_va_t FuncEntry) {
  auto *S = toSession(Sess);
  S->clearError();

  if (!prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/false))
    return dupStr(std::string());

  if (S->PipeResult.EVM)
    return dupStr(evm::dumpMedIR(S->PipeResult.EVM->Med));
  if (S->PipeResult.SBF)
    return dupStr(sbf::dumpMedIR(S->PipeResult.SBF->Med));

  for (const auto &F : S->PipeResult.MedFuncs) {
    if (F.Entry != FuncEntry)
      continue;

    std::string Out;
    emitMedView(F, nullptr, [&](llvm::StringRef Text, const IRRowOrigin &) {
      Out.append(Text.data(), Text.size());
    });
    return dupStr(Out);
  }

  S->setError("function not found in MedIR");
  return dupStr(std::string());
}

namespace {

Win64PrecallMemory precallMemory(llvm::StringRef Mode) {
  if (Mode == "v6")
    return Win64PrecallMemory::FlatV6;
  if (Mode == "v6-window")
    return Win64PrecallMemory::WindowV6;
  throw std::invalid_argument("original_call_state requires v6 or v6-window");
}

void requirePrecallImage(const BinaryImage &Image) {
  if (Image.Arch != Arch::X64 || Image.Format != BinaryFormat::COFF ||
      Image.IsRelocatable)
    throw std::invalid_argument(
        "original_call_state requires a linked Win64 image");
}

SourceViewOptions readSourceOptions(llvm::StringRef Text,
                                    llvm::StringRef Stage) {
  if (Text.size() > kMaxSourceOptionsBytes)
    throw std::invalid_argument("source options exceed 256 KiB");
  auto Parsed = llvm::json::parse(Text);
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    throw std::invalid_argument("source options must be a JSON object");
  }
  const auto *Object = Parsed->getAsObject();
  if (!Object)
    throw std::invalid_argument("source options must be a JSON object");
  SourceViewOptions Options;
  for (const auto &Field : *Object) {
    const llvm::StringRef Key = Field.first;
    if (Key != "symbolic" && Key != "llvm_optimization" &&
        Key != "llvm_passes" && Key != "llvm_control_flow" &&
        Key != "variable_types" && Key != "variable_edits" &&
        Key != "call_types" && Key != "stack_frame" &&
        Key != "original_call_state")
      throw std::invalid_argument("unknown source option: " + Key.str());
    if (Key != "symbolic" && Key != "variable_types" &&
        Key != "variable_edits" && Key != "call_types" &&
        Key != "stack_frame" && Key != "original_call_state" &&
        Stage != "llvmc")
      throw std::invalid_argument("LLVM options require llvmc");
  }
  if (Object->get("original_call_state")) {
    const auto Mode = Object->getString("original_call_state");
    if (Stage != "c" && Stage != "llvmc")
      throw std::invalid_argument("original_call_state requires c or llvmc");
    Options.PrecallMemory = precallMemory(Mode.value_or(""));
  }
  if (const auto *Frame = Object->getObject("stack_frame"))
    Options.StackFrame = readSourceStackFrame(*Frame);
  else if (Object->get("stack_frame"))
    throw std::invalid_argument("stack_frame must be an object");
  if (const auto *Calls = Object->getArray("call_types")) {
    if (Calls->size() > kMaxSourceCallEdits)
      throw std::invalid_argument(
          "at most 32 call-site declarations are supported per function");
    std::set<std::string> Seen;
    for (const auto &Value : *Calls) {
      const auto *Call = Value.getAsObject();
      if (!Call)
        throw std::invalid_argument(
            "a call-site declaration must be an object");
      SourceCallEdit Edit;
      Edit.Id = Call->getString("id").value_or("").str();
      Edit.Snapshot = Call->getString("snapshot").value_or("").str();
      Edit.Declaration = Call->getString("declaration").value_or("").str();
      if (Edit.Id.empty() || Edit.Id.size() > kMaxSourceEditIdBytes ||
          !Seen.insert(Edit.Id).second || Edit.Snapshot.empty() ||
          Edit.Snapshot.size() > kMaxSourceSnapshotBytes ||
          Edit.Declaration.empty() ||
          Edit.Declaration.size() > kMaxFunctionDeclarationBytes)
        throw std::invalid_argument("invalid call-site declaration identity");
      if (const auto *Actuals = Call->getArray("variadic_types")) {
        if (Actuals->size() > kMaxCallVariadicTypes)
          throw std::invalid_argument(
              "at most 32 actual variadic types are supported");
        for (const auto &Actual : *Actuals) {
          const auto Text = Actual.getAsString();
          if (!Text || Text->empty() ||
              Text->size() > kMaxFunctionDeclarationBytes)
            throw std::invalid_argument(
                "an actual variadic argument needs a type");
          Edit.VariadicTypes.push_back(Text->str());
        }
      } else if (Call->get("variadic_types"))
        throw std::invalid_argument("variadic_types must be an array");
      Options.CallTypes.push_back(std::move(Edit));
    }
  } else if (Object->get("call_types"))
    throw std::invalid_argument("call_types must be an array");
  if (const auto *Edits = Object->getArray("variable_edits")) {
    if (Edits->size() > kMaxSourceVariableAssociations)
      throw std::invalid_argument(
          "at most 64 variable associations are supported");
    for (const auto &Value : *Edits) {
      const auto *Item = Value.getAsObject();
      if (!Item)
        throw std::invalid_argument("a variable association must be an object");
      SourceVariableEdit Edit;
      Edit.Kind = Item->getString("kind").value_or("").str();
      Edit.From = Item->getString("from").value_or("").str();
      Edit.To = Item->getString("to").value_or("").str();
      Edit.Snapshot = Item->getString("snapshot").value_or("").str();
      if ((Edit.Kind != "map" && Edit.Kind != "split") || Edit.From.empty() ||
          Edit.From.size() > kMaxSourceEditIdBytes ||
          Edit.To.size() > kMaxSourceEditIdBytes ||
          (Edit.Kind == "map" && Edit.To.empty()) || Edit.Snapshot.empty() ||
          Edit.Snapshot.size() > kMaxSourceSnapshotBytes)
        throw std::invalid_argument("invalid variable association identity");
      Options.VariableEdits.push_back(std::move(Edit));
    }
  } else if (Object->get("variable_edits"))
    throw std::invalid_argument("variable_edits must be an array");
  if (const auto *Types = Object->getArray("variable_types")) {
    if (Types->size() > kMaxSourceVariableTypes)
      throw std::invalid_argument(
          "at most 256 source variable types are supported per view");
    for (const auto &Value : *Types) {
      const auto *Type = Value.getAsObject();
      if (!Type)
        throw std::invalid_argument("a source variable type must be an object");
      SourceViewOptions::VariableType Edit;
      auto ReadAddress = [&](llvm::StringRef Key) -> uint64_t {
        const auto Text = Type->getString(Key);
        uint64_t Address = 0;
        if (!Text || Text->getAsInteger(0, Address))
          throw std::invalid_argument(
              "a source variable type has an invalid owner address");
        return Address;
      };
      Edit.Function = ReadAddress("function");
      const auto Bytes = Type->getInteger("bytes");
      const auto Floating = Type->getBoolean("floating");
      if (!Bytes || *Bytes < 1 || *Bytes > 16 || !Floating)
        throw std::invalid_argument("a source variable type needs its original "
                                    "byte width and scalar class");
      Edit.Bytes = *Bytes;
      Edit.Floating = *Floating;
      if (Type->get("address"))
        Edit.Address = ReadAddress("address");
      Edit.Id = Type->getString("id").value_or("").str();
      Edit.Snapshot = Type->getString("snapshot").value_or("").str();
      Edit.Type = Type->getString("type").value_or("").str();
      if (Edit.Id.empty() || Edit.Id.size() > kMaxSourceEditIdBytes ||
          Edit.Snapshot.size() > kMaxSourceSnapshotBytes || Edit.Type.empty() ||
          Edit.Type.size() > kMaxFunctionDeclarationBytes)
        throw std::invalid_argument("invalid source variable type binding");
      Options.VariableTypes.push_back(std::move(Edit));
    }
  } else if (Object->get("variable_types")) {
    throw std::invalid_argument("variable_types must be an array");
  }
  if (Object->get("symbolic")) {
    auto Enabled = Object->getBoolean("symbolic");
    if (!Enabled)
      throw std::invalid_argument("symbolic must be a boolean");
    Options.Symbolic = *Enabled;
  }
  if (Object->get("llvm_optimization")) {
    auto Level = Object->getString("llvm_optimization");
    if (!Level)
      throw std::invalid_argument("llvm_optimization must be a string");
    using LevelKind = SourceViewOptions::LLVMOptimization;
    if (*Level == "basic")
      Options.LLVM = LevelKind::Basic;
    else if (*Level == "O0")
      Options.LLVM = LevelKind::O0;
    else if (*Level == "O1")
      Options.LLVM = LevelKind::O1;
    else if (*Level == "O2")
      Options.LLVM = LevelKind::O2;
    else if (*Level == "O3")
      Options.LLVM = LevelKind::O3;
    else if (*Level == "custom")
      Options.LLVM = LevelKind::Custom;
    else
      throw std::invalid_argument("unsupported LLVM source optimization");
  }
  if (Object->get("llvm_control_flow")) {
    auto Enabled = Object->getBoolean("llvm_control_flow");
    if (!Enabled)
      throw std::invalid_argument("llvm_control_flow must be a boolean");
    Options.RecoverControlFlow = *Enabled;
  }
  const auto *Passes = Object->getArray("llvm_passes");
  if (Options.LLVM == SourceViewOptions::LLVMOptimization::Custom) {
    if (!Passes ||
        Passes->size() >
            ::neverd::sdk::kNeverDCAPIDecompileReadSourceOptionsPassesSizeLimit)
      throw std::invalid_argument("custom requires at most four llvm_passes");
    Options.Passes = 0;
    for (const auto &Value : *Passes) {
      const auto Name = Value.getAsString();
      uint32_t Bit = 0;
      if (Name == "instcombine")
        Bit = SourceViewOptions::InstCombine;
      else if (Name == "early-cse")
        Bit = SourceViewOptions::EarlyCSE;
      else if (Name == "simplifycfg")
        Bit = SourceViewOptions::SimplifyCFG;
      else if (Name == "dce")
        Bit = SourceViewOptions::DCE;
      else
        throw std::invalid_argument("unsupported LLVM source pass");
      if (Options.Passes & Bit)
        throw std::invalid_argument("duplicate LLVM source pass");
      Options.Passes |= Bit;
    }
  } else if (Object->get("llvm_passes")) {
    throw std::invalid_argument("llvm_passes requires custom optimization");
  }
  return Options;
}

/// A source request borrows one variant; every exit restores ordinary views.
struct ScopedSourceView {
  Session &S;
  SourceViewOptions Previous;
  bool Swapped = false;
  bool CallsSwapped = false;
  std::vector<SourceCallEditResult> PreviousCallResults;
  void swapHighIR(Session::HighIRVariant &Variant) noexcept {
    S.PipeResult.HighFuncs.swap(Variant.HighFuncs);
    S.PipeResult.HighSources.swap(Variant.HighSources);
  }
  ScopedSourceView(Session &S, va_t Entry, const SourceViewOptions &Options,
                   bool High)
      : S(S), Previous(S.SourceOptions) {
    if (!Options.CallTypes.empty() || !Options.StackFrame.empty()) {
      prepareSourceCallVariant(S, Entry, Options);
      PreviousCallResults = std::move(S.CurrentCallResults);
      S.CurrentCallResults = S.CallVariant->Results;
      if (S.CallVariant->Result) {
        if (!High && S.CallVariant->TargetSignatures.empty()) {
          // Preserve the ordinary callee declarations. A call-site contract
          // changes only its own CallBase type, never its siblings' prototype.
          if (const auto *Base = S.ensureFunctionLlvmModule(
                  Entry, false, /*OriginalImageStorage=*/true))
            for (const auto &Function : *Base->Module)
              S.CallVariant->TargetSignatures.emplace(
                  Function.getName().str(),
                  std::pair{Function.getFunctionType(),
                            unsigned(Function.getCallingConv())});
          S.clearError();
        }
        std::swap(S.PipeResult, *S.CallVariant->Result);
        std::swap(S.NativeMedFuncs, S.CallVariant->Native);
        S.UsingAnalystCallContracts = CallsSwapped = true;
      }
    }
    if (!CallsSwapped && High && Options.Symbolic) {
      if (!S.EnhancedHighIR) {
        auto Variant = std::make_unique<Session::HighIRVariant>();
        PipelineOptions Policy;
        S.applyAnalysisOptions(Policy);
        Policy.AnalysisCache = &S.analysisCache();
        Policy.SymbolicHighC = true;
        // Project the same machine IR and call contracts as the ordinary
        // view. Retain its complete output even if the new projection fails.
        {
          swapHighIR(*Variant);
          llvm::scope_exit Restore([&] { swapHighIR(*Variant); });
          Pipeline().rebuildHighIR(S.Img, Policy, S.PipeResult,
                                   S.decompileDebug());
        }
        S.EnhancedHighIR = std::move(Variant);
      }
      swapHighIR(*S.EnhancedHighIR);
      Swapped = true;
    }
    S.SourceOptions = Options;
  }
  ~ScopedSourceView() {
    S.SourceOptions = Previous;
    if (Swapped)
      swapHighIR(*S.EnhancedHighIR);
    if (CallsSwapped) {
      std::swap(S.PipeResult, *S.CallVariant->Result);
      std::swap(S.NativeMedFuncs, S.CallVariant->Native);
      S.UsingAnalystCallContracts = false;
    }
    S.CurrentCallResults = std::move(PreviousCallResults);
  }
};

/// A page of \p Entry's LLVM IR view: its lines from \p Offset, where the
/// declarations before the function's own lines end and where the attribute
/// groups and metadata after them begin, and the image address each global
/// name on the page stands for.  No row maps to an instruction.
llvm::json::Object llvmViewPage(const LLVMFunctionView &View, va_t Entry,
                                size_t Offset, size_t Limit) {
  const llvm::StringRef Full(View.Text);
  const size_t Total = View.LineCount;
  const size_t First = std::min(Offset, Total);
  size_t Last = First + std::min(Limit, Total - First);
  const size_t ByteOffset =
      First == Last ? Full.size() : View.lineOffset(First);
  size_t End = First == Last ? ByteOffset : View.lineOffset(Last);
  // A page ends before the line that would pass its byte budget. Preserve
  // the complete line for the next request, including its newline.
  if (End - ByteOffset > limits::kMaxViewPageBytes) {
    const auto Fits = Full.substr(ByteOffset, limits::kMaxViewPageBytes);
    const size_t Break = Fits.rfind('\n');
    if (Break == llvm::StringRef::npos)
      throw std::length_error("an IR line exceeds the 2 MiB page budget");
    End = ByteOffset + Break + 1;
    Last = First + Fits.count('\n');
  }
  std::string Text = Full.slice(ByteOffset, End).str();
  llvm::json::Array References;
  auto It = llvm::partition_point(View.References, [&](const auto &Reference) {
    return Reference.Line < First;
  });
  for (; It != View.References.end() && It->Line < Last; ++It)
    References.push_back(
        llvm::json::Object{{"line", static_cast<int64_t>(It->Line)},
                           {"name", jsonSafeText(It->Name)},
                           {"address", vaHex(It->Address)}});
  llvm::json::Object Page{{"schema_version", 1},
                          {"address", vaHex(Entry)},
                          {"representation", "llvm"},
                          {"mapping_status", "unsupported_representation"},
                          {"provenance_complete", false},
                          {"text", std::move(Text)},
                          {"rows", llvm::json::Array()},
                          {"library_regions", llvm::json::Array()},
                          {"references", std::move(References)},
                          {"offset", static_cast<int64_t>(Offset)},
                          {"byte_offset", static_cast<int64_t>(ByteOffset)},
                          {"total_lines", static_cast<int64_t>(Total)},
                          {"complete", Last == Total}};
  Page["next_offset"] = Last == Total
                            ? llvm::json::Value(nullptr)
                            : llvm::json::Value(static_cast<int64_t>(Last));
  // The declarations of what the function refers to, before its own lines.
  if (View.DefinitionBegin > 0 && View.DefinitionBegin <= Full.size() &&
      Full[View.DefinitionBegin - 1] == '\n')
    Page["prelude"] = llvm::json::Object{
        {"lines", static_cast<int64_t>(View.PreludeLines)},
        {"end_byte", static_cast<int64_t>(View.DefinitionBegin)}};
  // The attribute groups and metadata it uses, after them.
  if (View.DefinitionEnd < Full.size())
    Page["epilogue"] = llvm::json::Object{
        {"lines", static_cast<int64_t>(View.EpilogueLines)},
        {"begin_byte", static_cast<int64_t>(View.DefinitionEnd)}};
  return Page;
}

} // namespace

const char *neverd_decompile_precall_v6(neverd_session_t Sess,
                                        neverd_va_t FuncEntry, int UseLLVM,
                                        const char *Memory) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  try {
    requirePrecallImage(S->Img);
    // Only the emitted source changes. Reuse the session's original machine IR.
    const auto Previous = S->SourceOptions.PrecallMemory;
    const llvm::scope_exit Restore(
        [&] { S->SourceOptions.PrecallMemory = Previous; });
    S->SourceOptions.PrecallMemory = precallMemory(Memory ? Memory : "");
    return UseLLVM ? neverd_decompile_llvm(Sess, FuncEntry)
                   : neverd_decompile(Sess, FuncEntry);
  } catch (const std::exception &E) {
    S->setError(E.what());
  } catch (...) {
    S->setError("unexpected original CALL source failure");
  }
  return nullptr;
}

const char *neverd_ir_view_ex_json(neverd_session_t Sess, neverd_va_t FuncEntry,
                                   const char *Representation, size_t Offset,
                                   size_t Limit, const char *OptionsJSON) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  try {
    const llvm::StringRef Stage = Representation ? Representation : "";
    if ((Stage != "c" && Stage != "llvmc" && Stage != "source" &&
         !sourceDialectFromKey(Stage)) ||
        Limit == 0 ||
        Limit > ::neverd::sdk::kNeverDCAPIDecompileNeverdIrViewExJsonLimit ||
        Offset > static_cast<size_t>(std::numeric_limits<int64_t>::max()))
      throw std::invalid_argument("invalid source view or paging bounds");
    const auto Options =
        readSourceOptions(OptionsJSON ? OptionsJSON : "{}", Stage);
    if (S->Processor) {
      if (Options == SourceViewOptions{})
        return neverd_ir_view_json(Sess, FuncEntry, Representation, Offset,
                                   Limit);
      throw std::invalid_argument("source transformations require native code");
    }
    if (Options.PrecallMemory != Win64PrecallMemory::None)
      requirePrecallImage(S->Img);
    const bool OriginalMIPSCalls =
        isMIPS(S->Img.Arch) && !Options.CallTypes.empty();
    if (!prepareFunction(Sess, FuncEntry,
                         OriginalMIPSCalls ? Session::PipelineDepth::LowIR
                                           : viewDepth(Stage)))
      return nullptr;
    if (S->PipeResult.EVM || S->PipeResult.SBF)
      throw std::invalid_argument("source transformations require native code");
    ScopedSourceView View(*S, FuncEntry, Options, Stage != "llvmc");
    return neverd_ir_view_json(Sess, FuncEntry, Representation, Offset, Limit);
  } catch (const std::exception &Error) {
    S->setError(Error.what());
  } catch (...) {
    S->setError("unexpected source transformation failure");
  }
  return nullptr;
}

const char *neverd_ir_view_json(neverd_session_t Sess, neverd_va_t FuncEntry,
                                const char *Representation, size_t Offset,
                                size_t Limit) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  try {
    if (!Representation || Limit == 0 ||
        Limit > ::neverd::sdk::kNeverDCAPIDecompileNeverdIrViewJsonLimit ||
        Offset > static_cast<size_t>(std::numeric_limits<int64_t>::max())) {
      S->setError("invalid IR view representation or paging bounds");
      return nullptr;
    }
    const llvm::StringRef Stage(Representation);
    if (!llvm::json::isUTF8(Stage)) {
      S->setError("IR view representation is not valid UTF-8");
      return nullptr;
    }
    if (S->Processor && Stage != "low" && Stage != "source" && Stage != "c" &&
        Stage != "llvmc") {
      S->setError("processor image does not provide the " + Stage.str() +
                  " view");
      return nullptr;
    }
    // The fast route's text needs no analysis of the function.
    if (const auto Kind = fastPageKind(Stage))
      return fastViewPage(*S, Sess, FuncEntry, static_cast<size_t>(Offset),
                          Limit, *Kind);
    llvm::json::Object Result;
    Result["schema_version"] = 1;
    Result["address"] = vaHex(FuncEntry);
    Result["representation"] = Stage;
    Result["rows"] = llvm::json::Array();
    // A missing prototype can itself prevent either C view from being built.
    // Expose the original occurrence from LowIR so that it can be typed.
    if (Stage == "call_sites") {
      if (!prepareFunction(Sess, FuncEntry, viewDepth(Stage)))
        return nullptr;
      const LowFunc *Low = S->findLowFunc(FuncEntry);
      if (!Low) {
        S->setError("original function operations are unavailable");
        return nullptr;
      }
      std::string Text;
      llvm::raw_string_ostream Stream(Text);
      llvm::json::OStream JSON(Stream);
      JSON.object([&] { writeCallSites(JSON, Low, sourceCallSnapshot(*Low)); });
      return dupStr(Stream.str());
    }
    if (Stage == "c" || Stage == "llvmc" || Stage == "source" ||
        sourceDialectFromKey(Stage)) {
      if (S->Img.Arch == Arch::EVM || S->Img.Arch == Arch::SBF) {
        Result["mapping_status"] = "unsupported_architecture";
        return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
      }
      // Rust and Go are offered for programs written in them.
      std::optional<SourceDialect> Dialect;
      if (Stage != "llvmc")
        Dialect = S->Processor ? std::optional{SourceDialect::C}
                               : viewDialect(*S, FuncEntry, Stage);
      if (Stage != "llvmc" && !Dialect) {
        Result["mapping_status"] = "unsupported_representation";
        Result["reason"] = unofferedDialectReason(
            sourceDialectFromKey(Stage).value_or(SourceDialect::C),
            S->Img.ExceptionMetadata.Runtime);
        return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
      }
      return sourcePageJSON(Sess, FuncEntry, Stage, Offset, Limit, Dialect);
    }
    if (Stage == "llvm") {
      if (!prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/false))
        return nullptr;
      // Bytecode keeps its whole module as its text (neverd_ir_llvm).
      if (S->PipeResult.EVM || S->PipeResult.SBF) {
        Result["mapping_status"] = "unsupported_architecture";
        return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
      }
      const LLVMFunctionView *View = functionLlvmView(*S, FuncEntry);
      if (!View)
        return nullptr;
      auto Page = llvmViewPage(*View, FuncEntry, Offset, Limit);
      return dupStr(jsonToString(llvm::json::Value(std::move(Page))));
    }
    const bool Assembly = isAssemblyView(Stage);
    if (Stage != "low" && Stage != "med" && Stage != "high" && !Assembly) {
      Result["mapping_status"] = "unsupported_representation";
      return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
    }
    if (!(S->Processor ? prepareProcessorView(*S, FuncEntry, Stage)
                       : prepareFunction(Sess, FuncEntry, viewDepth(Stage))))
      return nullptr;
    if (S->PipeResult.EVM || S->PipeResult.SBF) {
      Result["mapping_status"] = "unsupported_architecture";
      return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
    }
    const LowFunc *Low = S->findLowFunc(FuncEntry);
    const MedFunc *Med = nullptr;
    if (Stage == "med")
      for (const auto &F : S->PipeResult.MedFuncs)
        if (F.Entry == FuncEntry) {
          Med = &F;
          break;
        }
    const HighFunc *High =
        Stage == "high" ? S->findHighFunc(FuncEntry) : nullptr;
    if ((Stage == "low" && !Low) || (Stage == "med" && !Med) ||
        (Stage == "high" && !High)) {
      S->setError("function not found in requested IR stage");
      return nullptr;
    }
    if (!S->IRView || S->IRView->Entry != FuncEntry ||
        S->IRView->Stage != Stage) {
      // The same function may have millions of lines. Formatting its entire
      // IR and rebuilding canonical origins for every small page makes a
      // complete read quadratic. Keep one stage's text and physical lines
      // under the session's existing pipeline invalidation boundary.
      S->IRView.reset();
      auto View = std::make_shared<IRFunctionView>();
      View->Entry = FuncEntry;
      View->Stage = Stage.str();
      const IRRowSink Sink = [&](llvm::StringRef Chunk,
                                 const IRRowOrigin &Origin) {
        size_t Start = 0;
        while (Start < Chunk.size()) {
          const auto Newline = Chunk.find('\n', Start);
          const auto End =
              Newline == llvm::StringRef::npos ? Chunk.size() : Newline + 1;
          if (End - Start > limits::kMaxViewPageBytes)
            throw std::length_error("an IR line exceeds the 2 MiB page budget");
          View->Lines.push_back({View->Text.size() + Start, Origin});
          Start = End;
        }
        View->Text.append(Chunk.data(), Chunk.size());
      };
      if (Assembly)
        emitAssemblyView(Sess, *View, Sink);
      else if (Stage == "low")
        emitLowView(*Low, Sink, true, S->Processor.get());
      else if (Stage == "med")
        emitMedView(*Med, Low, Sink);
      else
        emitHighView(*High, Low, S->PipeResult.HighSources, Sink);
      if (!llvm::json::isUTF8(View->Text))
        throw std::invalid_argument("IR view text is not valid UTF-8");
      S->IRView = std::move(View);
    }
    const auto &View = *S->IRView;
    if (View.AssemblyLanguage)
      Result["dialect"] = sourceDialectKey(*View.AssemblyLanguage);
    if (View.Partial)
      Result["partial"] = true;
    const size_t Total = View.Lines.size();
    const size_t Begin = std::min(Offset, Total);
    const size_t RequestedEnd = Begin + std::min(Limit, Total - Begin);
    const size_t TextBegin =
        Begin < Total ? View.Lines[Begin].ByteOffset : View.Text.size();
    size_t TextEnd = TextBegin;
    llvm::json::Array Rows;
    auto Label =
        llvm::lower_bound(View.Labels, Begin, [](const auto &L, size_t Line) {
          return L.Line < Line;
        });
    for (size_t I = Begin; I < RequestedEnd; ++I) {
      const size_t Next =
          I + 1 < Total ? View.Lines[I + 1].ByteOffset : View.Text.size();
      if (Next - TextBegin > limits::kMaxViewPageBytes)
        break;
      const auto &Origin = View.Lines[I].Source;
      llvm::json::Object Row;
      Row["line"] = static_cast<int64_t>(I);
      Row["object_id"] = Assembly ? View.Stage + ":" + vaHex(FuncEntry) +
                                        ":line:" + std::to_string(I)
                                  : Origin.ObjectId;
      Row["kind"] = Origin.Kind;
      Row["mapping_status"] = Origin.Status;
      if (Label != View.Labels.end() && Label->Line == I) {
        Row["label"] = Label->Token;
        Row["label_address"] = vaHex(Label->Address);
        ++Label;
      }
      llvm::json::Array Addresses;
      if (Origin.Address)
        Addresses.push_back(vaHex(*Origin.Address));
      Row["addresses"] = std::move(Addresses);
      if (Origin.Sequence >= 0)
        Row["origin_seq"] = Origin.Sequence;
      Rows.push_back(std::move(Row));
      TextEnd = Next;
    }
    const size_t End = Begin + Rows.size();
    Result["mapping_status"] = "instruction_anchors";
    Result["provenance_complete"] = false;
    Result["text"] = View.Text.substr(TextBegin, TextEnd - TextBegin);
    Result["rows"] = std::move(Rows);
    Result["offset"] = static_cast<int64_t>(Offset);
    Result["total_lines"] = static_cast<int64_t>(Total);
    Result["complete"] = End == Total;
    if (End == Total)
      Result["next_offset"] = nullptr;
    else
      Result["next_offset"] = static_cast<int64_t>(End);
    return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
  } catch (const std::exception &Error) {
    S->setError(Error.what());
    return nullptr;
  } catch (...) {
    S->setError("unexpected IR view failure");
    return nullptr;
  }
}

namespace {
/// The call of \p Identifier that \p Line spells, `name(arguments)`, and its
/// arguments, split at the commas between them; none where \p Line spells no
/// whole call of it. Strings, characters and comments keep the commas and
/// parentheses they hold.
std::optional<std::pair<std::string, std::vector<std::string>>>
callExpressionIn(llvm::StringRef Line, llvm::StringRef Identifier) {
  const auto Named = [](char C) { return llvm::isAlnum(C) || C == '_'; };
  for (size_t At = Line.find(Identifier); At != llvm::StringRef::npos;
       At = Line.find(Identifier, At + 1)) {
    size_t Open = At + Identifier.size();
    if ((At && Named(Line[At - 1])) ||
        (Open < Line.size() && Named(Line[Open])))
      continue;
    while (Open < Line.size() && Line[Open] == ' ')
      ++Open;
    if (Open >= Line.size() || Line[Open] != '(')
      continue;
    std::vector<std::string> Arguments;
    std::string Current;
    int Depth = 0;
    for (size_t I = Open + 1; I < Line.size(); ++I) {
      const char C = Line[I];
      if (C == '/' && I + 1 < Line.size() && Line[I + 1] == '*') {
        const size_t Close = Line.find("*/", I + 2);
        if (Close == llvm::StringRef::npos)
          return std::nullopt;
        Current += Line.slice(I, Close + 2).str();
        I = Close + 1;
        continue;
      }
      if (C == '"' || C == '\'') {
        size_t End = I + 1;
        while (End < Line.size() && Line[End] != C)
          End += Line[End] == '\\' ? 2 : 1;
        if (End >= Line.size())
          return std::nullopt;
        Current += Line.slice(I, End + 1).str();
        I = End;
        continue;
      }
      if (C == ')' && !Depth) {
        const llvm::StringRef Last = llvm::StringRef(Current).trim();
        if (!Last.empty() || !Arguments.empty())
          Arguments.push_back(Last.str());
        return std::pair(Line.slice(At, I + 1).str(), std::move(Arguments));
      }
      if (C == ',' && !Depth) {
        Arguments.push_back(llvm::StringRef(Current).trim().str());
        Current.clear();
        continue;
      }
      if (C == '(' || C == '[' || C == '{')
        ++Depth;
      else if ((C == ')' || C == ']' || C == '}') && Depth)
        --Depth;
      Current += C;
    }
  }
  return std::nullopt;
}
} // namespace

const char *neverd_call_arguments_json(neverd_session_t Sess,
                                       neverd_va_t Callee, int MaxCallers) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  if (MaxCallers < 1 || MaxCallers > kMaxCallArgumentCallers) {
    S->setError("the caller count must be 1.." +
                std::to_string(kMaxCallArgumentCallers));
    return nullptr;
  }
  // The references, by the function each lies in, in address order.
  std::unique_ptr<const char, decltype(&neverd_free_string)> Raw(
      neverd_xrefs_to_json(Sess, Callee), neverd_free_string);
  auto Parsed = llvm::json::parse(Raw ? Raw.get() : "[]");
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    S->setError("references to the callee are unavailable");
    return nullptr;
  }
  std::map<va_t, std::pair<std::string, std::vector<va_t>>> Sites;
  if (const auto *References = Parsed->getAsArray())
    for (const auto &Reference : *References) {
      const auto *Row = Reference.getAsObject();
      const auto *Identity =
          Row ? Row->getObject("function_identity") : nullptr;
      uint64_t Site = 0, Caller = 0;
      if (!Identity || !Row->getString("from") ||
          Row->getString("from")->getAsInteger(0, Site) ||
          !Identity->getString("addr") ||
          Identity->getString("addr")->getAsInteger(0, Caller))
        continue;
      auto &Holder = Sites[Caller];
      if (Holder.first.empty())
        Holder.first = Identity->getString("name").value_or("").str();
      if (!llvm::is_contained(Holder.second, Site))
        Holder.second.push_back(Site);
    }
  llvm::json::Array Calls;
  size_t Read = 0;
  for (auto &[Caller, Holder] : Sites) {
    if (Read == static_cast<size_t>(MaxCallers))
      break;
    ++Read;
    llvm::sort(Holder.second);
    const auto Unread = [&](const std::string &Why) {
      for (const va_t Site : Holder.second)
        Calls.push_back(llvm::json::Object{{"caller", vaHex(Caller)},
                                           {"caller_name", Holder.first},
                                           {"site", vaHex(Site)},
                                           {"error", Why}});
    };
    // The C the code view shows, with the instructions each line maps to.
    const auto Route = Session::SourceRoute::ImageViewC;
    const Session::FunctionSource *Source =
        S->findFunctionSource(Caller, Route);
    if (!Source || !Source->Map) {
      CSourceMap Map;
      std::unique_ptr<const char, decltype(&neverd_free_string)> Owned(
          decompileHighC(Sess, Caller, &Map, Route), neverd_free_string);
      Source = S->findFunctionSource(Caller, Route);
      if (!Owned || !S->LastError.empty() || !Source || !Source->Map) {
        Unread(S->LastError.empty() ? "the caller has no C" : S->LastError);
        S->clearError();
        continue;
      }
    }
    try {
      if (!Source->View)
        Source->View = sourceFunctionView(*S, Caller, *Source);
    } catch (const std::exception &Failure) {
      Unread(Failure.what());
      continue;
    }
    const auto &Rows = Source->View->Rows;
    const llvm::StringRef Full(Source->Text);
    std::string Identifier;
    for (const CSourceName &Name : Source->Map->Names)
      if (Name.TheKind == CSourceName::Kind::Function && Name.Address &&
          *Name.Address == Callee) {
        Identifier = Name.Identifier;
        break;
      }
    for (const va_t Site : Holder.second) {
      llvm::json::Object Call{{"caller", vaHex(Caller)},
                              {"caller_name", Holder.first},
                              {"site", vaHex(Site)}};
      const auto Row = llvm::find_if(Rows, [&](const auto &Each) {
        return llvm::is_contained(Each.Addresses, Site);
      });
      if (Row == Rows.end()) {
        Call["mapping_status"] = "unmapped";
        Calls.push_back(std::move(Call));
        continue;
      }
      const size_t Next =
          Row + 1 == Rows.end() ? Full.size() : (Row + 1)->ByteOffset;
      const llvm::StringRef Line = Full.slice(Row->ByteOffset, Next).trim();
      Call["line"] = Line.str();
      if (!Identifier.empty())
        if (auto Spelled = callExpressionIn(Line, Identifier)) {
          Call["call"] = std::move(Spelled->first);
          llvm::json::Array Arguments;
          for (auto &Argument : Spelled->second)
            Arguments.push_back(std::move(Argument));
          Call["arguments"] = std::move(Arguments);
        }
      Calls.push_back(std::move(Call));
    }
  }
  return dupStr(jsonToString(
      llvm::json::Object{{"callee", vaHex(Callee)},
                         {"callee_identity", S->functionIdentity(Callee)},
                         {"callers", static_cast<int64_t>(Sites.size())},
                         {"complete", Read == Sites.size()},
                         {"calls", std::move(Calls)}}));
}

const char *neverd_ir_high(neverd_session_t Sess, neverd_va_t FuncEntry) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();

  if (!prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/true))
    return dupStr(std::string());

  if (S->PipeResult.EVM)
    return dupStr(evm::dumpHighIR(S->PipeResult.EVM->High));
  if (S->PipeResult.SBF)
    return dupStr(sbf::dumpHighIR(S->PipeResult.SBF->High));

  const HighFunc *HF = S->findHighFunc(FuncEntry);
  if (!HF) {
    S->setError(missingHighFunctionReason(S->PipeResult, S->Img, FuncEntry));
    return dupStr(std::string());
  }

  std::string Out;
  llvm::raw_string_ostream OS(Out);
  try {
    emitHighView(
        *HF, nullptr, S->PipeResult.HighSources,
        [&](llvm::StringRef Text, const IRRowOrigin &) { OS << Text; });
  } catch (const std::exception &Error) {
    S->setError(Error.what());
    return nullptr;
  }

  return dupStr(Out);
}

const char *neverd_ir_llvm(neverd_session_t Sess, neverd_va_t FuncEntry) {
  auto *S = toSession(Sess);
  S->clearError();

  if (!prepareFunction(Sess, FuncEntry, /*NeedHighIR=*/false))
    return dupStr(std::string());
  if (S->PipeResult.EVM || S->PipeResult.SBF) {
    if (!S->ensureLlvmModule()) {
      if (S->LastError.empty())
        S->setError("failed to generate LLVM module");
      return dupStr(std::string());
    }
    return dupStr(S->PipeResult.EVM
                      ? evm::emitLLVMText(*S->PipeResult.LlvmModule)
                      : sbf::emitLLVMText(*S->PipeResult.LlvmModule));
  }

  // The function in a module of its own, with what it refers to.
  const LLVMFunctionView *View = functionLlvmView(*S, FuncEntry);
  return dupStr(View ? View->Text : std::string());
}

// ===--------------------------------------------------------------------===//
// High-level pipeline: lift module
// ===--------------------------------------------------------------------===//

namespace {

/// The functions a lifted module leaves out, as comments at its head: each
/// the pipeline refused, and each whose body LLVM emission refused, which the
/// module declares only.
std::string notLiftedNotes(const PipelineResult &Result) {
  std::vector<std::pair<const PipelineFunctionAudit *, std::string>> LeftOut;
  for (const PipelineFunctionAudit &Audit : Result.FunctionAudits)
    switch (Audit.Disposition) {
    case PipelineFunctionDisposition::RejectedLowIR:
    case PipelineFunctionDisposition::RejectedIncomplete:
    case PipelineFunctionDisposition::RejectedUnwindlessNonLeaf:
    case PipelineFunctionDisposition::MedIRFailed:
      LeftOut.emplace_back(&Audit, functionAuditReason(Audit));
      break;
    default:
      if (!Audit.LLVMDiagnostic.empty())
        LeftOut.emplace_back(&Audit,
                             "llvm-emission-failed; " + Audit.LLVMDiagnostic);
      break;
    }
  llvm::stable_sort(LeftOut, [](const auto &A, const auto &B) {
    return A.first->Entry < B.first->Entry;
  });
  std::string Notes;
  for (auto &[Audit, Reason] : LeftOut) {
    // A comment ends with its line.
    std::replace(Reason.begin(), Reason.end(), '\n', ' ');
    Notes += "; neverd.not-lifted: " +
             (Audit->Name.empty() ? "sub_" + llvm::utohexstr(Audit->Entry)
                                  : Audit->Name) +
             " at 0x" + llvm::utohexstr(Audit->Entry) + ": " + Reason + "\n";
  }
  return Notes;
}

} // namespace

const char *neverd_lift_module(neverd_session_t Sess, const char *InputPath,
                               int NoOpt, int MaxFunctions) {
  auto *S = static_cast<Session *>(Sess);
  PipelineRunner R;
  std::string Err;
  if (!R.loadAnalysis(InputPath, Err, S)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }

  PipelineOptions Opts;
  Opts.LiftMode = true;
  // A body the LLVM emitter refuses is declared only and named at the text's
  // head, as a function the pipeline refuses is, instead of failing the
  // lift of every other function.
  Opts.OmitRefusedLLVMBodies = true;
  Opts.NoOpt = NoOpt != 0;
  Opts.MaxFunctions = MaxFunctions > 0 ? static_cast<size_t>(MaxFunctions) : 0;
  if (S) {
    S->applyAnalysisOptions(Opts);
  }
  if (!R.run(Opts, Err)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }
  if (!R.Result.LlvmModule)
    return nullptr;

  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  OS << notLiftedNotes(R.Result);
  R.Result.LlvmModule->print(OS, nullptr);
  return dupStr(Buf);
}

// ===--------------------------------------------------------------------===//
// High-level pipeline: lift dump (LowIR / MedIR / HighIR)
// ===--------------------------------------------------------------------===//

const char *neverd_lift_dump(neverd_session_t Sess, const char *InputPath,
                             int Level, int MaxFunctions) {
  auto *S = static_cast<Session *>(Sess);
  PipelineRunner R;
  std::string Err;
  if (!R.loadAnalysis(InputPath, Err, S)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }

  PipelineOptions Opts;
  Opts.MaxFunctions = MaxFunctions > 0 ? static_cast<size_t>(MaxFunctions) : 0;
  if (S) {
    S->applyAnalysisOptions(Opts);
  }
  if (Level == 0)
    Opts.DumpLow = true;
  else if (Level == 1)
    Opts.DumpMed = true;
  else
    Opts.DumpHigh = true;
  // The C API returns the dump as a string. Printing it from inside the shared
  // library as well gives Windows DLL and executable instances of llvm::outs()
  // independent buffers whose flush order is not deterministic.
  Opts.EmitDumpOutput = false;
  if (!R.run(Opts, Err)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }

  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  if (R.Result.EVM) {
    if (Level == 0)
      OS << evm::dumpLowIR(R.Result.EVM->Low);
    else if (Level == 1)
      OS << evm::dumpMedIR(R.Result.EVM->Med);
    else
      OS << evm::dumpHighIR(R.Result.EVM->High);
  } else if (R.Result.SBF) {
    if (Level == 0)
      OS << sbf::dumpLowIR(R.Result.SBF->Low);
    else if (Level == 1)
      OS << sbf::dumpMedIR(R.Result.SBF->Med);
    else
      OS << sbf::dumpHighIR(R.Result.SBF->High);
  } else if (Level == 0)
    Pipeline::dumpLowIR(R.Result.LowFuncs, OS);
  else if (Level == 1)
    Pipeline::dumpMedIR(R.Result.MedFuncs, OS);
  else
    Pipeline::dumpHighIR(R.Result.HighFuncs, OS);
  return dupStr(Buf);
}

// ===--------------------------------------------------------------------===//
// High-level pipeline: decompile all
// ===--------------------------------------------------------------------===//

/// The functions of a whole-program run, as a session lists them: the
/// image's function symbols, then each function the pipeline found that no
/// symbol begins.
static std::vector<FuncInfo> runFunctions(const PipelineRunner &R) {
  std::vector<FuncInfo> Functions;
  llvm::DenseSet<va_t> Entries;
  for (const Symbol *Sym : R.Img.getFunctionSymbols())
    if (Entries.insert(Sym->Addr).second)
      Functions.push_back({Sym->Addr, Sym->Size, Sym->Name});
  std::vector<va_t> SortedEntries(Entries.begin(), Entries.end());
  for (const LowFunc &Function : R.Result.LowFuncs)
    SortedEntries.push_back(Function.Entry);
  llvm::sort(SortedEntries);
  for (const LowFunc &Function : R.Result.LowFuncs)
    if (Entries.insert(Function.Entry).second)
      Functions.push_back({Function.Entry,
                           listedFunctionSize(Function, SortedEntries),
                           Function.Name});
  return Functions;
}

/// The local types of the session's input, over \p R's own image and debug
/// information, when the session holds the file \p InputPath names, as the
/// command line loads it first: the prototypes of the routines the program
/// names and calls, the user's declarations and the records units define.
/// Null where the session holds another file or has nothing to add.
static std::unique_ptr<LocalTypesDebugContext>
localTypesOf(Session *S, const char *InputPath, PipelineRunner &R,
             const DebugContext &NoDebugInformation) {
  if (!S || !S->Loaded || S->FilePath.empty())
    return nullptr;
  std::error_code Error;
  if (!std::filesystem::equivalent(S->FilePath,
                                   std::filesystem::u8path(InputPath), Error))
    return nullptr;
  std::map<va_t, std::string> Declarations = S->functionDeclarations();
  // Types that do not read, as a PDB's may not, leave the output as the
  // program's debug information alone makes it, the session's error kept.
  const std::string LastError = S->LastError;
  const types::TypeLibrary *Library = S->readLocalTypes();
  S->LastError = LastError;
  if (!Library ||
      (!R.Dbg && Declarations.empty() && Library->prototypes().empty()))
    return nullptr;
  std::vector<types::HeaderLibrary> Headers;
  for (const Session::JoinedHeaders &Joined : S->LocalTypeHeaders)
    if (Joined.Error.empty())
      Headers.push_back(Joined.Library);
  return std::make_unique<LocalTypesDebugContext>(
      R.Dbg ? *R.Dbg : NoDebugInformation,
      std::make_shared<types::TypeLibrary>(*Library), std::move(Declarations),
      &R.Img, std::move(Headers), S->SigDB.buildNameMap(),
      S->LocalTypeEntryType, S->programMain(), S->LocalTypeEntryDeclaration,
      windowsEntryPoints(R.Img, R.Dbg.get(), R.DbgKind));
}

static const char *decompileAllImpl(neverd_session_t Sess,
                                    const char *InputPath, int UseLlvmRoute,
                                    neverd_output_language_t Language,
                                    int NoOpt, int MaxFunctions,
                                    const std::set<va_t> *Only = nullptr) {
  auto *S = static_cast<Session *>(Sess);
  PipelineRunner R;
  std::string Err;
  if (!R.loadAnalysis(InputPath, Err, S)) {
    if (S)
      S->setError(Err);
    return nullptr;
  }
  const NullDebugContext NoDebugInformation;
  const std::unique_ptr<LocalTypesDebugContext> LocalTypes =
      localTypesOf(S, InputPath, R, NoDebugInformation);
  DebugContext *Debug = LocalTypes ? LocalTypes.get() : R.Dbg.get();
  // The definitions of the records a unit names, which a Rust or Go
  // spelling of it defines as its own.
  std::optional<CSourceLocalTypes> Held;
  const auto recordDefinitions = [&](CEmitterOptions &COpts) {
    if (LocalTypes && holdsLocalTypes(*LocalTypes)) {
      COpts.RecordTypeName = [&](llvm::StringRef Name) {
        return LocalTypes->cTypeName(Name);
      };
      COpts.RecordSourceName = [&](llvm::StringRef Name) {
        return LocalTypes->sourceTypeName(Name);
      };
      COpts.RecordDefinitions = [&](const std::vector<TypeRef> &Records) {
        CRecordDefinitions Definitions = LocalTypes->definitions(Records);
        if (!Definitions.Text.empty())
          Held = CSourceLocalTypes{Definitions.Text, Definitions.Types,
                                   Definitions.DeclaredTypes,
                                   Definitions.HeaderTypes};
        return Definitions;
      };
    }
  };

  PipelineOptions Opts;
  Opts.NoOpt = NoOpt != 0;
  Opts.MaxFunctions = MaxFunctions > 0 ? static_cast<size_t>(MaxFunctions) : 0;
  if (S) {
    S->applyAnalysisOptions(Opts);
  }
  // A unit of selected functions is written as the whole program is: one
  // the pipeline refuses is named at its head and left out.
  if (Only) {
    Opts.OnlyFunctionEntries = *Only;
    Opts.OmitRefusedFunctions = true;
  }
  if (UseLlvmRoute) {
    Opts.LiftMode = true;
    // The unit names a body the LLVM emitter refuses and leaves it out.
    Opts.OmitRefusedLLVMBodies = true;
  }
  Opts.SourceProjection = true;
  // Symbolic source simplification is the caller's explicit choice for the
  // whole program, never a default.
  if (S && S->SourceSymbolic) {
    Opts.SymbolicHighC = true;
    Opts.SymbolicLLVMSource = true;
  }
  // A named ARM function with no instruction-state evidence is not a
  // candidate for either C route.  One the request names fails it; a whole
  // unit leaves it out and names it at its head, with why, as it does a
  // function the pipeline refuses, so the omission is never silent.
  std::string ModeNotes;
  std::set<va_t> ModeUnknownEntries;
  if (R.Img.Arch == Arch::ARM) {
    for (const Symbol &Sym : R.Img.Symbols) {
      if (!Sym.IsFunc || R.Img.isImportStubAt(Sym.Addr) ||
          (!Opts.OnlyFunctionEntries.empty() &&
           !Opts.OnlyFunctionEntries.count(Sym.Addr)))
        continue;
      if (auto Reason = missingARMModeReason(R.Img, Sym.Addr)) {
        if (!Opts.OnlyFunctionEntries.empty()) {
          if (S)
            S->setError(*Reason);
          return nullptr;
        }
        if (ModeUnknownEntries.insert(Sym.Addr).second)
          ModeNotes += notDecompiledNote(
              Sym.Name.empty() ? "sub_" + llvm::utohexstr(Sym.Addr) : Sym.Name,
              Sym.Addr, *Reason);
      }
    }
  }
  bool Ran = R.run(Opts, Err, Debug);
  // A selected function's machine-faithful attempt served its native SEH
  // lowering alone. Where that lowering did not take, or took but has no C,
  // the C reads the function in its analysis view, as a unit that does not
  // select it does.
  if (UseLlvmRoute) {
    std::set<va_t> AnalysisView = unloweredNativeSEHSelections(R.Result);
    if (AnalysisView.empty())
      AnalysisView = unprintedNativeSEHSelections(R, Debug);
    if (!AnalysisView.empty()) {
      Opts.AnalysisViewEntries.insert(AnalysisView.begin(), AnalysisView.end());
      Ran = R.run(Opts, Err, Debug);
    }
  }
  if (!Ran) {
    if (S)
      S->setError(Err);
    return nullptr;
  }

  std::string Buf;
  llvm::raw_string_ostream OS(Buf);

  if (R.Result.EVM) {
    if (UseLlvmRoute) {
      if (S)
        S->setError("LLVM-to-C route is not supported for EVM; use the "
                    "dedicated C backend");
      return nullptr;
    }
    // A contract's own language is Solidity.
    if (Language == NEVERD_OUTPUT_SOLIDITY ||
        Language == NEVERD_OUTPUT_SOURCE) {
      auto Output = evm::emitSolidity(*R.Result.EVM);
      if (!Output) {
        if (S)
          S->setError(llvm::toString(Output.takeError()));
        return nullptr;
      }
      return dupStr(*Output);
    }
    if (Language == NEVERD_OUTPUT_RUST || Language == NEVERD_OUTPUT_GO ||
        Language == NEVERD_OUTPUT_CPP) {
      if (S)
        S->setError(Language == NEVERD_OUTPUT_RUST
                        ? "Rust output is not supported for EVM bytecode"
                    : Language == NEVERD_OUTPUT_GO
                        ? "Go output is not supported for EVM bytecode"
                        : "C++ output is not supported for EVM bytecode");
      return nullptr;
    }
    auto Output = evm::emitC(*R.Result.EVM);
    if (!Output) {
      if (S)
        S->setError(llvm::toString(Output.takeError()));
      return nullptr;
    }
    return dupStr(*Output);
  }

  if (R.Result.SBF) {
    if (UseLlvmRoute) {
      if (S)
        S->setError("LLVM-to-C route is not supported for SBF; use the "
                    "dedicated C or Rust backend");
      return nullptr;
    }
    if (Language == NEVERD_OUTPUT_SOLIDITY || Language == NEVERD_OUTPUT_GO ||
        Language == NEVERD_OUTPUT_CPP) {
      if (S)
        S->setError(Language == NEVERD_OUTPUT_SOLIDITY
                        ? "Solidity output is supported only for EVM bytecode"
                    : Language == NEVERD_OUTPUT_GO
                        ? "Go output is not supported for SBF programs"
                        : "C++ output is not supported for SBF programs");
      return nullptr;
    }
    // A Solana program's own language is Rust.
    if (Language == NEVERD_OUTPUT_RUST || Language == NEVERD_OUTPUT_SOURCE) {
      auto Output = sbf::emitRust(*R.Result.SBF);
      if (!Output) {
        if (S)
          S->setError(llvm::toString(Output.takeError()));
        return nullptr;
      }
      return dupStr(*Output);
    }
    auto Output = sbf::emitC(*R.Result.SBF);
    if (!Output) {
      if (S)
        S->setError(llvm::toString(Output.takeError()));
      return nullptr;
    }
    return dupStr(*Output);
  }

  if (Language == NEVERD_OUTPUT_SOLIDITY) {
    if (S)
      S->setError("Solidity output is supported only for EVM bytecode");
    return nullptr;
  }
  // Native code reads in the language a request names, or its own: the
  // HighC source, spelled in it.
  const LanguageRuntimeInfo &ImageLanguage = R.Img.ExceptionMetadata.Runtime;
  std::optional<SourceDialect> Dialect;
  if (Language == NEVERD_OUTPUT_RUST)
    Dialect = SourceDialect::Rust;
  else if (Language == NEVERD_OUTPUT_CPP)
    Dialect = SourceDialect::Cpp;
  else if (Language == NEVERD_OUTPUT_GO)
    Dialect = SourceDialect::Go;
  else if (Language == NEVERD_OUTPUT_SOURCE)
    Dialect = dialectOfRuntime(ImageLanguage.Runtime);
  if (Dialect &&
      !llvm::is_contained(offeredSourceDialects(ImageLanguage), *Dialect)) {
    if (Language != NEVERD_OUTPUT_SOURCE) {
      if (S)
        S->setError(unofferedDialectReason(*Dialect, ImageLanguage));
      return nullptr;
    }
    Dialect.reset();
  }
  if (Dialect == SourceDialect::C)
    Dialect.reset();
  if (Dialect && UseLlvmRoute) {
    if (S)
      S->setError("Source-language output spells the HighC route");
    return nullptr;
  }

  // A function the pipeline refused is named at the unit's head, once.
  OS << ModeNotes << refusedFunctionNotes(R.Result, ModeUnknownEntries);
  // Data takes the names a session's listing of the image gives it.
  const std::optional<DataAccessWidths> AccessWidths =
      collectDataAccessWidths(R.Img, runFunctions(R));
  // The functions the run translated, whose calling convention the unit
  // states where the original's callers use another.
  std::vector<va_t> Entries;
  for (const LowFunc &Function : R.Result.LowFuncs)
    Entries.push_back(Function.Entry);
  if (UseLlvmRoute) {
    if (!R.Result.LlvmModule)
      return nullptr;
    CEmitterOptions COpts;
    COpts.TheArch = R.Img.Arch;
    COpts.Format = R.Img.abiFormat();
    COpts.UserNames = S ? &S->Renames : nullptr;
    COpts.AccessWidths = AccessWidths ? &*AccessWidths : nullptr;
    recordDefinitions(COpts);
    // As in HighC's unit, a definition whose C cannot be written is left out
    // and named.
    std::vector<CEmitterOptions::RefusedDefinition> RefusedDefinitions;
    COpts.RefusedDefinitions = &RefusedDefinitions;
    std::set<std::string> SupportFiles;
    COpts.SupportFiles = &SupportFiles;
    std::string Unit;
    try {
      llvm::raw_string_ostream UnitOS(Unit);
      LLVMCEmitter Emitter;
      // The unit leaves out a definition whose IR fails verification; IR
      // the verifier rejects otherwise has no C, and the unit is not empty.
      if (!Emitter.emit(*R.Result.LlvmModule, UnitOS, COpts, Debug, &R.Img))
        throw std::runtime_error("LLVM IR failed verification");
    } catch (const std::exception &Error) {
      if (S)
        S->setError(emissionFailure(Error));
      return nullptr;
    }
    OS << leftOutDefinitionNotes(R.Result)
       << refusedDefinitionNotes(RefusedDefinitions)
       << supportNote(SupportFiles) << callableNote(R.Img, Entries) << Unit;
  } else {
    CEmitterOptions COpts;
    COpts.TheArch = R.Img.Arch;
    COpts.Format = R.Img.abiFormat();
    COpts.Image = &R.Img;
    COpts.UserNames = S ? &S->Renames : nullptr;
    COpts.AccessWidths = AccessWidths ? &*AccessWidths : nullptr;
    std::vector<CSourceName> Names;
    COpts.StructuredExceptionSyntax = Dialect.has_value();
    if (Dialect)
      COpts.SourceNames = &Names;
    recordDefinitions(COpts);
    COpts.WholeProgram = true;
    // A definition whose C cannot be written is left out and named, as a
    // function the pipeline refused is.
    std::vector<CEmitterOptions::RefusedDefinition> RefusedDefinitions;
    COpts.RefusedDefinitions = &RefusedDefinitions;
    std::set<std::string> SupportFiles;
    COpts.SupportFiles = &SupportFiles;
    std::string Unit;
    try {
      llvm::raw_string_ostream UnitOS(Unit);
      HighCEmitter Emitter;
      Emitter.emit(R.Result.HighFuncs, UnitOS, COpts, Debug);
    } catch (const std::exception &Error) {
      if (S)
        S->setError(emissionFailure(Error));
      return nullptr;
    }
    OS << refusedDefinitionNotes(RefusedDefinitions)
       << supportNote(SupportFiles) << callableNote(R.Img, Entries) << Unit;
    if (Dialect) {
      SourceDialectOptions Options;
      Options.Dialect = *Dialect;
      Options.TheArch = R.Img.Arch;
      Options.Format = R.Img.abiFormat();
      Options.Names = Names;
      if (LocalTypes)
        Options.Types = &LocalTypes->library();
      if (Held)
        Options.HeaderTypes = Held->HeaderTypes;
      if (*Dialect == SourceDialect::Rust || *Dialect == SourceDialect::Go)
        Options.LocalTypes =
            dialectLocalTypes(LocalTypes.get(), Buf, Held, *Dialect);
      return dupStr(spellInDialect(Buf, Options).Text);
    }
  }
  return dupStr(Buf);
}

const char *neverd_decompile_all(neverd_session_t Sess, const char *InputPath,
                                 int UseLlvmRoute, int NoOpt,
                                 int MaxFunctions) {
  return decompileAllImpl(Sess, InputPath, UseLlvmRoute, NEVERD_OUTPUT_C, NoOpt,
                          MaxFunctions);
}

const char *neverd_decompile_all_ex(neverd_session_t Sess,
                                    const char *InputPath,
                                    neverd_output_language_t Language,
                                    int NoOpt, int MaxFunctions) {
  const bool KnownLanguage = [&] {
    switch (Language) {
#define NEVERD_OUTPUT_LANGUAGE(NAME, VALUE, SPELLING, DISPLAY_NAME)            \
  case NEVERD_OUTPUT_##NAME:                                                   \
    return true;
#include "neverd/OutputLanguages.def"
    }
    return false;
  }();
  if (!KnownLanguage) {
    if (auto *S = static_cast<Session *>(Sess))
      S->setError("unknown output language");
    return nullptr;
  }
  return decompileAllImpl(Sess, InputPath, 0, Language, NoOpt, MaxFunctions);
}

const char *neverd_decompile_functions(neverd_session_t Sess,
                                       const char *InputPath,
                                       neverd_output_language_t Language,
                                       const neverd_va_t *Entries, int Count) {
  auto *S = static_cast<Session *>(Sess);
  if (!Entries || Count < 1 || Count > kMaxSourceEntriesPerQuery) {
    if (S)
      S->setError("entries must name 1 to " +
                  std::to_string(kMaxSourceEntriesPerQuery) + " functions");
    return nullptr;
  }
  const std::set<va_t> Only(Entries, Entries + Count);
  // The selection is checked against the image it is lifted from.
  if (S && S->Loaded && S->Img.Arch != Arch::EVM && S->Img.Arch != Arch::SBF)
    for (const va_t Entry : Only) {
      if (!S->Img.hasExecutableCodeOwnerAt(Entry)) {
        S->setError("no native code at " + vaHex(Entry));
        return nullptr;
      }
    }
  return decompileAllImpl(Sess, InputPath, 0, Language, 0, 0, &Only);
}

// ===--------------------------------------------------------------------===//
// Inject hello world pass
// ===--------------------------------------------------------------------===//

int neverd_inject_hello(neverd_session_t Sess) {
  auto *S = static_cast<Session *>(Sess);
  if (!S || !S->PipeResult.LlvmModule) {
    if (S)
      S->setError("no LLVM module available");
    return 1;
  }
  Pipeline::runHelloWorldPass(*S->PipeResult.LlvmModule);
  return 0;
}

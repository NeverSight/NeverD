//===- NeverDCAPIFast.cpp - Fast decompile C API --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Adapts the fast decompile route to a loaded session.
//===----------------------------------------------------------------------===//

#include "neverd/sdk/NeverDCAPIFast.h"

#include "FastPrototypes.h"
#include "FastSessionLoad.h"
#include "FastTextStream.h"
#include "FastView.h"
#include "SessionImpl.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/fast/Limits.h"
#include "neverd/loader/COFF/PEProgramExports.h"
#include "neverd/loader/Go/GoRuntimeEH.h"
#include "neverd/loader/LinuxKernelExports.h"
#include "neverd/sdk/Limits.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/NativeFormatting.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

namespace {
std::optional<va_t> probeFastPEExport(const char *Path, llvm::StringRef Name) {
  if (!llvm::sys::fs::is_regular_file(Path))
    return std::nullopt;
  // No trailing NUL is needed. The probe need only page in PE metadata.
  auto File = llvm::MemoryBuffer::getFile(Path, /*IsText=*/false,
                                          /*RequiresNullTerminator=*/false);
  if (!File)
    return std::nullopt;
  return findARM64PEExportVA(llvm::arrayRefFromStringRef((*File)->getBuffer()),
                             Name);
}

/// The PE images a restricted load reads one function of as the full load
/// does; see fastReadMayRestrictLoad().
bool restrictedReadIsExact(uint16_t Machine) {
  return Machine == llvm::COFF::IMAGE_FILE_MACHINE_ARM64;
}

bool canReadFastPEExport(const Session &S, va_t Entry, llvm::StringRef Name) {
  // Go and project/debug metadata can change the function inventory. Those
  // inputs go through the ordinary load and lookup.
  const auto *Export = S.Img.findExport(Name);
  return S.Img.isCOFF() && S.Img.Arch == Arch::AArch64 &&
         !S.Img.IsRelocatable && Export && Export->Addr == Entry &&
         S.Img.isFunctionEntryCandidateAt(Entry) && !S.PackedProject &&
         S.DbgKind == DebugInfoKind::None && S.DbgFiles.empty() &&
         S.Renames.empty() && S.FunctionEdits.empty() &&
         S.FunctionAttributeEdits.empty() && S.DataItems.empty() &&
         S.BytePatches.empty() && !go_loader::hasGoRuntimeMetadata(S.Img);
}

std::optional<fast::FastBytecodeOptions> bytecodeOptions(const Session &S) {
  if (S.Img.Arch != Arch::EVM && S.Img.Arch != Arch::SBF)
    return std::nullopt;
  fast::FastBytecodeOptions Settings;
  Settings.EVM.Fork = S.EVMFork;
  Settings.EVM.Strict = S.EVMStrict;
  Settings.SBF.VersionOverride = S.SBFVersion;
  Settings.SBF.Strict = S.SBFStrict;
  Settings.SBF.Profile = S.SBFProfile;
  return Settings;
}

/// The session's functions with their names, as the route takes them.
std::vector<std::pair<va_t, std::string>> listedFunctions(const Session &S) {
  std::vector<std::pair<va_t, std::string>> Functions;
  Functions.reserve(S.Functions.size());
  for (const FuncInfo &Function : S.Functions)
    Functions.emplace_back(Function.Entry, Function.Name);
  return Functions;
}

/// Whether the route can read the session's image, its functions
/// discovered. False with the session's error set when it cannot.
bool readyForRoute(Session &S, neverd_session_t Sess) {
  S.clearError();
  if (!S.Loaded) {
    S.setError("no binary loaded");
    return false;
  }
  if (const std::optional<std::string> Why =
          fast::fastDecompileRefusal(S.Img)) {
    S.setError(*Why);
    return false;
  }
  // The entries are the session's discovered functions, as a caller of
  // neverd_session_discover_functions() lists them.
  if (neverd_session_discover_functions(Sess) < 0)
    return false;
  S.clearError();
  return true;
}

/// The session's fast view, a view read for other functions, names or
/// prototypes dropped first.
FastFunctionsView &currentFastView(Session &S) {
  const auto Stated = statedFunctions(S);
  if (S.FastView && S.FastView->Stated != Stated)
    S.FastView.reset();
  if (S.FastView && S.FastView->Revision != S.FunctionListRevision) {
    // The same spelling can acquire a stated origin. In that case it
    // no longer admits a kernel label on an explicit local read.
    if (S.Img.AArch64LinuxKernel) {
      S.FastView->Local = {};
      S.FastView->LocalLineStarts.clear();
    }
    const auto &Listed = S.FastView->Listed;
    if (std::equal(S.Functions.begin(), S.Functions.end(), Listed.begin(),
                   Listed.end(), [](const FuncInfo &F, const auto &Known) {
                     return F.Entry == Known.first && F.Name == Known.second;
                   }))
      // Only what the route does not read changed.
      S.FastView->Revision = S.FunctionListRevision;
    else
      S.FastView.reset();
  }
  if (!S.FastView) {
    auto View = std::make_shared<FastFunctionsView>(listedFunctions(S));
    View->Revision = S.FunctionListRevision;
    View->Stated = Stated;
    S.FastView = std::move(View);
  }
  return *S.FastView;
}

fast::FastViewReader &reader(Session &S, FastFunctionsView &View) {
  if (!View.Reader)
    View.Reader.emplace(S.Img, View.Listed, View.Stated.get(),
                        fast::FastViewReader::NameLifetime::Borrow);
  return *View.Reader;
}

/// Keep an explicitly requested kernel label local. The reader and any
/// prepared pages still refer to the original names in View.Listed.
llvm::Error readNativeLocal(Session &S, FastFunctionsView &View, va_t Entry,
                            fast::FastDecompileOutput &Output) {
  if (S.Img.AArch64LinuxKernel) {
    const auto I = S.functionIndexAt(Entry);
    if (I && S.Functions[*I].Origin == NameOrigin::Synthesized) {
      std::string Name = View.Listed[*I].second;
      nameSelectedKernelFunction(S.Img, Entry, Name);
      if (Name != View.Listed[*I].second) {
        auto Selected = View.Listed;
        Selected[*I].second = std::move(Name);
        return fast::fastDecompileFunction(S.Img, Selected, Entry, Output,
                                           nullptr, nullptr, View.Stated.get());
      }
    }
  }
  return reader(S, View).readLocal(Entry, Output);
}

/// Read one body without following calls or populating the exact pages.
bool readLocalFastView(Session &S, FastFunctionsView &View, va_t Entry) {
  auto &Output = View.Local.Output;
  if (!View.LocalIsPreview && !Output.Functions.empty() &&
      Output.Functions.front().Entry == Entry)
    return true;
  const auto Settings = bytecodeOptions(S);
  fast::FastDecompileOutput Local;
  if (llvm::Error Failure =
          Settings ? fast::fastDecompileFunction(S.Img, View.Listed, Entry,
                                                 Local, nullptr, &*Settings,
                                                 View.Stated.get())
                   : runWithPipelineStack([&] {
                       return readNativeLocal(S, View, Entry, Local);
                     })) {
    S.setError(llvm::toString(std::move(Failure)));
    return false;
  }
  Output = std::move(Local);
  View.LocalIsPreview = false;
  View.LocalLineStarts.clear();
  return true;
}

/// Read the whole image so that every listed function can be paged.
/// False with the session's error when the read fails.
bool readWholeFastView(Session &S, FastFunctionsView &View) {
  View.Reader.reset();
  const auto Settings = bytecodeOptions(S);
  fast::FastViewPages Pages;
  if (llvm::Error Failure =
          Pages.read(S.Img, View.Listed, Settings ? &*Settings : nullptr,
                     View.Stated.get())) {
    S.setError(llvm::toString(std::move(Failure)));
    return false;
  }
  View.Pages = std::move(Pages);
  View.NeedsWhole = {};
  View.ByEntry.clear();
  View.LineStarts.clear();
  View.Complete = true;
  return true;
}

const char *fastDecompileText(neverd_session_t Sess, std::optional<va_t> Only) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  try {
    if (!readyForRoute(*S, Sess))
      return nullptr;
    if (Only) {
      auto &View = currentFastView(*S);
      if (!readLocalFastView(*S, View, *Only))
        return nullptr;
      const auto &Function = View.Local.Output.Functions.front();
      if (!Function.LeftOut.empty()) {
        S->setError(Function.LeftOut);
        return nullptr;
      }
      return dupStr(Function.Text);
    }
    const auto Functions = listedFunctions(*S);
    const auto Settings = bytecodeOptions(*S);
    const auto Stated = statedFunctions(*S);
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    if (llvm::Error Failure = fast::fastDecompile(
            S->Img, Functions, OS, nullptr, Settings ? &*Settings : nullptr,
            Stated.get())) {
      S->setError(llvm::toString(std::move(Failure)));
      return nullptr;
    }
    return dupStr(Text);
  } catch (const std::exception &E) {
    S->setError(std::string("fast decompile failed: ") + E.what());
    return nullptr;
  }
}

// Stream the keys in the same order as json::Object. The fast route
// answers many bounded requests without producing any text.
const char *
emptyFastPage(va_t Entry, llvm::StringRef Status,
              std::optional<llvm::StringRef> Reason = std::nullopt) {
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  J.object([&] {
    J.attribute("address", vaHex(Entry));
    J.attribute("mapping_status", Status);
    if (Reason)
      J.attribute("reason", *Reason);
    J.attribute("representation", "fast");
    J.attributeArray("rows", [] {});
    J.attribute("schema_version", 1);
  });
  OS.flush();
  return dupStr(Buf);
}

struct FastTextRange {
  size_t Total, Begin, End;
  size_t TextBegin, TextEnd;
  bool Repeated;
};

FastTextRange fastTextRange(FastFunctionsView &View, size_t Index, bool Local,
                            llvm::StringRef Text, size_t Offset, size_t Limit) {
  // A prepared view can expose every function in the image. When the
  // whole text fits, count its lines without retaining an offset for each
  // one. A final newline ends a line but never starts another.
  if (View.Complete && !Local && !Offset &&
      Text.size() <= ::neverd::limits::kMaxViewPageBytes &&
      !View.LineStarts.count(Index)) {
    const size_t Lines = Text.empty() ? 0 : 1 + Text.drop_back().count('\n');
    if (Lines <= Limit)
      return {Lines, 0, Lines, 0, Text.size(), false};
  }

  auto &Starts = Local ? View.LocalLineStarts : View.LineStarts[Index];
  const auto &Windows = View.Windows;
  const bool Repeated =
      !Starts.empty() && Windows.Page == Index && Windows.Local == Local;
  if (Starts.empty() && !Text.empty()) {
    Starts.push_back(0);
    for (size_t I = 0; I + 1 < Text.size(); ++I)
      if (Text[I] == '\n')
        Starts.push_back(I + 1);
  }
  const size_t Total = Starts.size();
  const size_t Begin = std::min(Offset, Total);
  const size_t RequestedEnd = Begin + std::min(Limit, Total - Begin);
  // Bound the text before collecting instruction anchors. A page that
  // cannot hold even its first line must not send the same offset back.
  const auto Position = [&](size_t I) {
    return I < Total ? Starts[I] : Text.size();
  };
  const size_t TextBegin = Position(Begin);
  size_t End = Begin;
  while (End < RequestedEnd &&
         Position(End + 1) - TextBegin <= ::neverd::limits::kMaxViewPageBytes)
    ++End;
  return {Total, Begin, End, TextBegin, Position(End), Repeated};
}

/// Instruction positions are in address order. Lines can run backwards
/// and recur, so keep an enclosing interval and still check each line.
template <typename Fn>
void visitPageInstructions(const fast::FastViewPages &Pages,
                           FastPageWindows &Windows, bool Repeated,
                           size_t Total, size_t Begin, size_t End, Fn Visit) {
  if (Begin == End)
    return;
  constexpr size_t Width = kFastViewLinesPerGroup;
  if (!Repeated || Total < kMinFastViewIndexedLines || End - Begin > Width)
    return Pages.forEachInstruction(Windows.Page, Visit);

  if (Windows.Groups.empty()) {
    std::vector<FastPageWindows::Span> Groups(1 + (Total - 1) / Width);
    size_t I = 0;
    Pages.forEachInstruction(Windows.Page, [&](va_t Address, uint32_t Line) {
      if (Line < Total) {
        auto &G = Groups[Line / Width];
        G.First = std::min(G.First, I);
        G.End = I + 1;
      }
      ++I;
      Visit(Address, Line);
    });
    Windows.Groups = std::move(Groups);
    return;
  }

  FastPageWindows::Span Range;
  for (size_t I = Begin / Width; I <= (End - 1) / Width; ++I) {
    const auto &G = Windows.Groups[I];
    Range.First = std::min(Range.First, G.First);
    Range.End = std::max(Range.End, G.End);
  }
  if (Range.First < Range.End)
    Pages.forEachInstruction(Windows.Page, Range.First, Range.End, Visit);
}

void writeFastRow(llvm::json::OStream &J, size_t Line,
                  llvm::ArrayRef<va_t> Addresses) {
  // Rows contain only fixed schema strings and numbers. Keep the source
  // text and all other strings on the normal JSON escaping path.
  J.rawValue([&](llvm::raw_ostream &OS) {
    OS << R"({"addresses":[)";
    for (auto [I, Address] : llvm::enumerate(Addresses)) {
      if (I)
        OS << ',';
      OS << '"';
      llvm::write_hex(OS, Address, llvm::HexPrintStyle::PrefixUpper);
      OS << '"';
    }
    OS << (Addresses.empty() ? R"(],"kind":"text","line":)"
                             : R"(],"kind":"statement","line":)")
       << Line
       << (Addresses.empty()
               ? R"(,"mapping_status":"unmapped","object_id":)"
               : R"(,"mapping_status":"instruction_anchor","object_id":)")
       << Line << '}';
  });
}

} // namespace

const char *neverd::sdk::tryReadFastPEExport(
    neverd_session_t Sess, const char *Path, const char *Name,
    bool (*HasAnalysisSections)(neverd_session_t)) {
  auto *S = toSession(Sess);
  if (!S || S->Loaded || S->RequestedLoad ||
      !S->RestrictedFunctionEntries.empty() || !HasAnalysisSections || !Path ||
      !*Path || !Name || !*Name ||
      llvm::StringRef(Name).starts_with(kAutoFuncPrefix))
    return nullptr;
  const auto Entry = probeFastPEExport(Path, Name);
  if (!Entry)
    return nullptr;

  neverd_session_restrict_function(Sess, *Entry);
  if (neverd_session_load(Sess, Path) &&
      canReadFastPEExport(*S, *Entry, Name) && !HasAnalysisSections(Sess) &&
      neverd_session_discover_functions(Sess) >= 0) {
    const int Found = neverd_func_find_by_name(Sess, Name);
    // Discovery can prove an exported entry before its first unwind range,
    // as happens with shrink-wrapped ARM64 prologues, or with no unwind row.
    if (Found >= 0 && neverd_func_entry(Sess, Found) == *Entry &&
        S->Img.hasAuthenticatedFunctionEntryAt(*Entry))
      if (const char *Text = neverd_fast_decompile_function(Sess, *Entry))
        return Text;
  }

  neverd_session_restrict_function(Sess, 0);
  return nullptr;
}

int neverd::sdk::writeFastDecompile(neverd_session_t Sess, FastTextWrite Write,
                                    void *Context, bool ReleaseFileBytes) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  if (!Write) {
    S->setError("no writer for the text");
    return -1;
  }
  try {
    if (!readyForRoute(*S, Sess))
      return -1;
    const auto Functions = listedFunctions(*S);
    const auto Settings = bytecodeOptions(*S);
    const auto Stated = statedFunctions(*S);
    if (ReleaseFileBytes && S->Img.Arch != Arch::EVM)
      std::vector<uint8_t>().swap(S->Img.Raw);
    // The route writes once it has read every function.
    FastTextStream OS(Write, Context);
    if (llvm::Error Failure = fast::fastDecompile(
            S->Img, Functions, OS, nullptr, Settings ? &*Settings : nullptr,
            Stated.get())) {
      S->setError(llvm::toString(std::move(Failure)));
      return -1;
    }
    return 0;
  } catch (const std::exception &E) {
    S->setError(std::string("fast decompile failed: ") + E.what());
    return -1;
  }
}

bool neverd::sdk::fastReadMayRestrictLoad(const char *Path) {
  if (!Path || !*Path || !llvm::sys::fs::is_regular_file(Path))
    return true;
  auto File = llvm::MemoryBuffer::getFile(Path, /*IsText=*/false,
                                          /*RequiresNullTerminator=*/false);
  if (!File)
    return true;
  const std::optional<uint16_t> Machine =
      peImageMachine(llvm::arrayRefFromStringRef((*File)->getBuffer()));
  return !Machine || restrictedReadIsExact(*Machine);
}

const char *neverd_fast_decompile(neverd_session_t Sess) {
  return fastDecompileText(Sess, std::nullopt);
}

const char *neverd_fast_decompile_function(neverd_session_t Sess,
                                           neverd_va_t Entry) {
  return fastDecompileText(Sess, Entry);
}

const char *neverd::sdk::fastViewPage(Session &S, neverd_session_t Handle,
                                      va_t Entry, size_t Offset, size_t Limit,
                                      FastPageKind Kind) {
  if (!S.Loaded) {
    S.setError("no binary loaded");
    return nullptr;
  }
  // A program the route does not read says so, as another view does of an
  // architecture it does not take.
  if (const std::optional<std::string> Why = fast::fastDecompileRefusal(S.Img))
    return emptyFastPage(Entry, "unsupported_architecture", *Why);
  if (neverd_session_discover_functions(Handle) < 0)
    return nullptr;
  S.clearError();
  FastFunctionsView &View = currentFastView(S);
  const bool Preview = Kind == FastPageKind::Preview;
  const bool Local = Preview || Kind == FastPageKind::Local;
  const bool Bounded = Kind == FastPageKind::Bounded;
  if (Preview) {
    // Keep at most one speculative body. A preview neither warms the exact
    // slots nor changes the answer to a later, unrestricted local request.
    const auto &Cached = View.Local.Output.Functions;
    if (!View.LocalIsPreview || Cached.empty() ||
        Cached.front().Entry != Entry) {
      if (View.PreviewMisses.contains(Entry))
        return emptyFastPage(Entry, "needs_full_fast_analysis");
      auto Page =
          runWithPipelineStack([&] { return reader(S, View).preview(Entry); });
      if (!Page) {
        S.setError(llvm::toString(Page.takeError()));
        return nullptr;
      }
      if (!*Page) {
        View.PreviewMisses.remember(Entry);
        return emptyFastPage(Entry, "needs_full_fast_analysis");
      }
      View.Local = {};
      View.Local.Output.Functions.push_back(std::move(**Page));
      View.LocalLineStarts.clear();
      View.LocalIsPreview = true;
    }
  } else if (Local) {
    if (!readLocalFastView(S, View, Entry))
      return nullptr;
  } else if (!View.Complete && !View.ByEntry.count(Entry)) {
    if (View.Listed.size() > 1 && !View.NeedsWhole.contains(Entry) &&
        (Bounded ||
         View.ByEntry.size() < fast::limits::kMaxIndependentViewFunctions)) {
      auto Single =
          runWithPipelineStack([&] { return reader(S, View).read(Entry); });
      if (!Single) {
        S.setError(llvm::toString(Single.takeError()));
        return nullptr;
      }
      if (*Single) {
        auto &Pages = View.Pages.Output.Functions;
        if (Pages.size() == fast::limits::kMaxIndependentViewFunctions) {
          const size_t I = View.NextPage;
          View.NextPage = (I + 1) % Pages.size();
          View.ByEntry.erase(Pages[I].Entry);
          View.ByEntry.try_emplace(Entry, I);
          Pages[I] = std::move(**Single);
          View.LineStarts.erase(I);
        } else {
          View.ByEntry.try_emplace(Entry, Pages.size());
          Pages.push_back(std::move(**Single));
        }
      } else {
        // An empty result, unlike an error, answers the same question for
        // every requested line. A whole view can still supply the page.
        View.NeedsWhole.remember(Entry);
      }
    }
    if (!View.ByEntry.count(Entry)) {
      if (Bounded)
        return emptyFastPage(Entry, "needs_full_fast_analysis");
      if (!readWholeFastView(S, View))
        return nullptr;
    }
  }
  const auto &Pages = Local ? View.Local : View.Pages;
  const auto &Functions = Pages.Output.Functions;
  size_t Index;
  if (Local) {
    Index = 0;
  } else if (View.Complete) {
    // FastDecompileOutput keeps one page per entry in address order.
    const auto It =
        std::lower_bound(Functions.begin(), Functions.end(), Entry,
                         [](const fast::FastFunctionText &F, va_t Address) {
                           return F.Entry < Address;
                         });
    if (It == Functions.end() || It->Entry != Entry) {
      S.setError("no listed function starts at this address");
      return nullptr;
    }
    Index = It - Functions.begin();
  } else {
    Index = View.ByEntry.find(Entry)->second;
  }
  const fast::FastFunctionText &Function = Functions[Index];
  // The text without the blank line that parts it from the next function
  // in the route's whole output.
  llvm::StringRef Text = Function.Text;
  while (Text.ends_with("\n\n"))
    Text = Text.drop_back();
  const auto [Total, Begin, End, TextBegin, TextEnd, Repeated] =
      fastTextRange(View, Index, Local, Text, Offset, Limit);
  auto &Windows = View.Windows;
  if (!Repeated)
    Windows = {Index, Local, {}};
  if (End == Begin && Begin < Total) {
    S.setError("a fast view line exceeds the page byte limit");
    return nullptr;
  }
  // The statement's own instruction first, then the others placed there.
  llvm::SmallVector<llvm::SmallVector<va_t, 1>> Into(End - Begin);
  Pages.forEachLine(Index, Begin, End, [&](uint32_t Line, va_t Address) {
    Into[Line - Begin].push_back(Address);
  });
  visitPageInstructions(Pages, Windows, Repeated, Total, Begin, End,
                        [&](va_t Address, uint32_t Line) {
                          if (Line < Begin || Line >= End)
                            return;
                          auto &At = Into[Line - Begin];
                          if (!At.empty() && At.front() != Address)
                            At.push_back(Address);
                        });

  // Write directly from the cached text and the anchors on this page.
  std::string Buf;
  Buf.reserve(kFastViewEnvelopeReserveBytes + (TextEnd - TextBegin) +
              (End - Begin) * kFastViewRowReserveBytes);
  llvm::raw_string_ostream OS(Buf);
  // Coalesce the short writes for each anchor and line number.
  OS.SetBuffered();
  llvm::json::OStream J(OS);
  J.object([&] {
    J.attribute("address", vaHex(Entry));
    J.attribute("complete", End == Total);
    J.attribute("dialect", "c");
    if (Preview)
      J.attribute("function_only", true);
    if (!Function.LeftOut.empty())
      J.attribute("left_out", Function.LeftOut);
    J.attribute("mapping_status", "instruction_anchors");
    if (End == Total)
      J.attribute("next_offset", nullptr);
    else
      J.attribute("next_offset", static_cast<int64_t>(End));
    J.attribute("offset", static_cast<int64_t>(Offset));
    if (Function.Partial)
      J.attribute("partial", true);
    J.attribute("provenance_complete", false);
    J.attribute("representation", "fast");
    J.attributeArray("rows", [&] {
      for (size_t I = Begin; I < End; ++I)
        writeFastRow(J, I, Into[I - Begin]);
    });
    J.attribute("schema_version", 1);
    J.attribute("text", Text.slice(TextBegin, TextEnd));
    J.attribute("total_lines", static_cast<int64_t>(Total));
  });
  OS.flush();
  return dupStr(Buf);
}

int neverd_prepare_fast_view(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  try {
    if (!readyForRoute(*S, Sess))
      return 0;
    FastFunctionsView &View = currentFastView(*S);
    return View.Complete || readWholeFastView(*S, View) ? 1 : 0;
  } catch (const std::exception &E) {
    S->setError(std::string("fast decompile failed: ") + E.what());
    return 0;
  }
}

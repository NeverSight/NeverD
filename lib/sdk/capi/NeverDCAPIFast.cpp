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
#include "FastView.h"
#include "SessionImpl.h"

#include "neverd/Common.h"
#include "neverd/Limits.h"
#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/fast/Limits.h"
#include "neverd/loader/COFF/PEProgramExports.h"
#include "neverd/loader/Go/GoRuntimeEH.h"
#include "neverd/sdk/Limits.h"

#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <memory>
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

/// The session's fast view of \p Only (every listed function when empty),
/// a view read for other functions, names, prototypes or scope dropped first.
FastFunctionsView &currentFastView(Session &S, std::optional<va_t> Only) {
  const auto Stated = statedFunctions(S);
  if (S.FastView && (S.FastView->Only != Only || S.FastView->Stated != Stated))
    S.FastView.reset();
  if (S.FastView && S.FastView->Revision != S.FunctionListRevision) {
    std::vector<std::pair<va_t, std::string>> Listed = listedFunctions(S);
    if (Listed == S.FastView->Listed)
      // Only what the route does not read changed.
      S.FastView->Revision = S.FunctionListRevision;
    else
      S.FastView.reset();
  }
  if (!S.FastView) {
    auto View = std::make_shared<FastFunctionsView>();
    View->Only = Only;
    View->Revision = S.FunctionListRevision;
    View->Listed = listedFunctions(S);
    View->Stated = Stated;
    S.FastView = std::move(View);
  }
  return *S.FastView;
}

/// Reads the whole scope of \p View, which then pages every function in it.
/// False with the session's error when the read fails.
bool readWholeFastView(Session &S, FastFunctionsView &View) {
  View.Reader.reset();
  const auto Settings = bytecodeOptions(S);
  fast::FastViewPages Pages;
  if (llvm::Error Failure =
          View.Only
              ? fast::fastDecompileFunction(
                    S.Img, View.Listed, *View.Only, Pages.Output, nullptr,
                    Settings ? &*Settings : nullptr, View.Stated.get())
              : Pages.read(S.Img, View.Listed, Settings ? &*Settings : nullptr,
                           View.Stated.get())) {
    S.setError(llvm::toString(std::move(Failure)));
    return false;
  }
  View.Pages = std::move(Pages);
  View.ByEntry.clear();
  View.LineStarts.clear();
  View.Complete = true;
  return true;
}

/// Gives what is written to it to a caller's writer, in pieces.
class TextWriterStream final : public llvm::raw_ostream {
public:
  TextWriterStream(FastTextWrite Write, void *Context)
      : Write(Write), Context(Context) {
    SetBufferSize(kFastTextWriteBytes);
  }
  ~TextWriterStream() override { flush(); }

private:
  void write_impl(const char *Bytes, size_t Size) override {
    Write(Context, Bytes, Size);
    Position += Size;
  }
  uint64_t current_pos() const override { return Position; }

  FastTextWrite Write;
  void *Context;
  uint64_t Position = 0;
};

const char *fastDecompileText(neverd_session_t Sess, std::optional<va_t> Only) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  try {
    if (!readyForRoute(*S, Sess))
      return nullptr;
    const auto Functions = listedFunctions(*S);
    const auto Settings = bytecodeOptions(*S);
    const auto Stated = statedFunctions(*S);
    if (Only) {
      fast::FastDecompileOutput View;
      if (auto Failure = fast::fastDecompileFunction(
              S->Img, Functions, *Only, View, nullptr,
              Settings ? &*Settings : nullptr, Stated.get())) {
        S->setError(llvm::toString(std::move(Failure)));
        return nullptr;
      }
      const auto &Function = View.Functions.front();
      if (!Function.LeftOut.empty()) {
        S->setError(Function.LeftOut);
        return nullptr;
      }
      return dupStr(Function.Text);
    }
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
    TextWriterStream OS(Write, Context);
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
                                      bool Local, bool Bounded) {
  llvm::json::Object Result;
  Result["schema_version"] = 1;
  Result["address"] = vaHex(Entry);
  Result["representation"] = "fast";
  Result["rows"] = llvm::json::Array();
  if (!S.Loaded) {
    S.setError("no binary loaded");
    return nullptr;
  }
  // A program the route does not read says so, as another view does of an
  // architecture it does not take.
  if (const std::optional<std::string> Why =
          fast::fastDecompileRefusal(S.Img)) {
    Result["mapping_status"] = "unsupported_architecture";
    Result["reason"] = *Why;
    return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
  }
  if (neverd_session_discover_functions(Handle) < 0)
    return nullptr;
  S.clearError();
  FastFunctionsView &View =
      currentFastView(S, Local ? std::optional<va_t>(Entry) : std::nullopt);
  if (!View.Complete && !View.ByEntry.count(Entry)) {
    if (!Local && View.Listed.size() > 1 &&
        (Bounded ||
         View.ByEntry.size() < fast::limits::kMaxIndependentViewFunctions)) {
      if (!View.Reader)
        View.Reader.emplace(S.Img, View.Listed, View.Stated.get());
      auto Single = View.Reader->read(Entry);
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
      }
    }
    if (!View.ByEntry.count(Entry)) {
      if (Bounded) {
        Result["mapping_status"] = "needs_full_fast_analysis";
        return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
      }
      if (!readWholeFastView(S, View))
        return nullptr;
    }
  }
  const auto &Functions = View.Pages.Output.Functions;
  size_t Index;
  if (View.Complete) {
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
  std::vector<size_t> &Starts = View.LineStarts[Index];
  if (Starts.empty() && !Text.empty()) {
    Starts.push_back(0);
    for (size_t I = 0; I + 1 < Text.size(); ++I)
      if (Text[I] == '\n')
        Starts.push_back(I + 1);
  }
  const size_t Total = Starts.size();
  const size_t Begin = std::min(Offset, Total);
  const size_t RequestedEnd = Begin + std::min(Limit, Total - Begin);
  const size_t TextBegin = Begin < Total ? Starts[Begin] : Function.Text.size();
  size_t TextEnd = TextBegin;
  llvm::json::Array Rows;
  // The statement's own instruction first, then the others placed there.
  std::vector<std::vector<va_t>> Into(RequestedEnd - Begin);
  View.Pages.forEachLine(Index, Begin, RequestedEnd,
                         [&](uint32_t Line, va_t Address) {
                           Into[Line - Begin].push_back(Address);
                         });
  View.Pages.forEachInstruction(Index, [&](va_t Address, uint32_t Line) {
    if (Line < Begin || Line >= RequestedEnd)
      return;
    auto &At = Into[Line - Begin];
    if (!At.empty() && At.front() != Address)
      At.push_back(Address);
  });
  for (size_t I = Begin; I < RequestedEnd; ++I) {
    const size_t Next = I + 1 < Total ? Starts[I + 1] : Text.size();
    if (Next - TextBegin > ::neverd::limits::kMaxViewPageBytes)
      break;
    llvm::json::Object Row;
    Row["line"] = static_cast<int64_t>(I);
    Row["object_id"] = static_cast<int64_t>(I);
    llvm::json::Array Addresses;
    if (!Into[I - Begin].empty()) {
      for (va_t Address : Into[I - Begin])
        Addresses.push_back(vaHex(Address));
      Row["kind"] = "statement";
      Row["mapping_status"] = "instruction_anchor";
    } else {
      Row["kind"] = "text";
      Row["mapping_status"] = "unmapped";
    }
    Row["addresses"] = std::move(Addresses);
    Rows.push_back(std::move(Row));
    TextEnd = Next;
  }
  const size_t End = Begin + Rows.size();
  Result["mapping_status"] = "instruction_anchors";
  Result["provenance_complete"] = false;
  Result["dialect"] = "c";
  if (!Function.LeftOut.empty())
    Result["left_out"] = Function.LeftOut;
  Result["text"] = Text.substr(TextBegin, TextEnd - TextBegin).str();
  Result["rows"] = std::move(Rows);
  Result["offset"] = static_cast<int64_t>(Offset);
  Result["total_lines"] = static_cast<int64_t>(Total);
  Result["complete"] = End == Total;
  if (End == Total)
    Result["next_offset"] = nullptr;
  else
    Result["next_offset"] = static_cast<int64_t>(End);
  return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
}

int neverd_prepare_fast_view(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  try {
    if (!readyForRoute(*S, Sess))
      return 0;
    FastFunctionsView &View = currentFastView(*S, std::nullopt);
    return View.Complete || readWholeFastView(*S, View) ? 1 : 0;
  } catch (const std::exception &E) {
    S->setError(std::string("fast decompile failed: ") + E.what());
    return 0;
  }
}

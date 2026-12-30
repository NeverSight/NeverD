//===- WasmRecovery.cpp - C of a WebAssembly module -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The C writer reads names and data through an image: the carrier's image
/// of a module holds its linear memory's active data segments at their
/// addresses, its globals' initial values at theirs, and a symbol for each
/// function and global.
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/WasmRecovery.h"

#include "VMDocumentSources.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/SourceCallTypeHint.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/SourceCallOccurrence.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/Wasm/WasmLowering.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Wasm/WasmCode.h"
#include "neverd/loader/Wasm/WasmModule.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/pipeline/VMDocument.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>

namespace neverd {
namespace {

/// The bytes of a WebAssembly page.
constexpr uint64_t kWasmPageBytes = 65536;

using wasm::ConstantExpr;
using wasm::DataSegment;
using wasm::ExternalKind;
using wasm::WasmLayout;

/// \p Text as a C identifier.
std::string identifier(llvm::StringRef Text) {
  std::string Name;
  for (char C : Text)
    Name += llvm::isAlnum(C) || C == '_' ? C : '_';
  if (Name.empty() || llvm::isDigit(Name.front()))
    Name.insert(Name.begin(), '_');
  return Name;
}

/// The C name of each function and global, unique within the module.
struct Names {
  std::map<va_t, std::string> Functions;
  std::vector<std::string> Globals;
  std::vector<std::string> Tables;
  // Keep inventory and --function stable when C needs a private spelling.
  std::map<va_t, std::string> Labels;
  const std::string &label(va_t Entry) const {
    auto It = Labels.find(Entry);
    return It == Labels.end() ? Functions.at(Entry) : It->second;
  }
};

Names nameModule(const wasm::Module &M) {
  Names N;
  llvm::StringSet<> Used;
  const auto Unique = [&](std::string Name, llvm::StringRef Kind,
                          uint32_t Index) {
    if (!Used.insert(Name).second) {
      Name += "_" + Kind.str() + std::to_string(Index);
      Used.insert(Name);
    }
    return Name;
  };
  std::map<uint32_t, std::string> Exported, ExportedGlobals, ExportedTables;
  for (const wasm::Export &E : M.Exports) {
    if (E.Kind == ExternalKind::Function)
      Exported.emplace(E.Index, E.Name);
    else if (E.Kind == ExternalKind::Global)
      ExportedGlobals.emplace(E.Index, E.Name);
    else if (E.Kind == ExternalKind::Table)
      ExportedTables.emplace(E.Index, E.Name);
  }
  // The C library routines the lowering calls take their own names first;
  // a function of the module that shares one steps aside.
  const auto Reserve = [&](WasmLayout::Helper H) {
    Used.insert(WasmLayout::helperName(H));
    N.Functions.emplace(WasmLayout::helperAddress(H),
                        WasmLayout::helperName(H));
  };
  Reserve(WasmLayout::Helper::MemoryCopy);
  Reserve(WasmLayout::Helper::MemoryFill);
  for (auto H : WasmLayout::ExceptionHelpers)
    Reserve(H);
  for (uint32_t F = 0; F < M.functionCount(); ++F) {
    std::string Name;
    const wasm::Import *Imported = M.importedFunction(F);
    if (const auto It = M.FunctionNames.find(F); It != M.FunctionNames.end())
      Name = It->second;
    else if (const auto It = Exported.find(F); It != Exported.end())
      Name = It->second;
    else if (Imported)
      Name = Imported->Module == "env"
                 ? Imported->Name
                 : Imported->Module + "_" + Imported->Name;
    else
      Name = "func" + std::to_string(F);
    // An import is the host's function of its WebAssembly type, not the C
    // library routine it may share a name with (`env.puts` takes an i32):
    // its module names it apart.
    if (Imported && libc::isKnownFunction(identifier(Name)))
      Name = Imported->Module + "_" + Name;
    const va_t Entry = WasmLayout::functionAddress(M, F);
    const auto &Spelling =
        N.Functions.emplace(Entry, Unique(identifier(Name), "func", F))
            .first->second;
    // When only a caller is emitted, HighC has no definition to distinguish
    // this function from a same-named C library declaration.
    if (!Imported && libc::isKnownFunction(Spelling))
      N.Labels.emplace(Entry, Spelling);
  }
  for (uint32_t G = 0; G < M.globalCount(); ++G) {
    std::string Name = "global" + std::to_string(G);
    if (const auto It = ExportedGlobals.find(G); It != ExportedGlobals.end())
      Name = It->second;
    else {
      uint32_t Seen = 0;
      for (const wasm::Import &I : M.Imports)
        if (I.Kind == ExternalKind::Global && Seen++ == G)
          Name = I.Name;
    }
    N.Globals.push_back(Unique(identifier(Name), "global", G));
  }
  const uint32_t Tables = M.ImportedTables + uint32_t(M.Tables.size());
  for (uint32_t T = 0; T < Tables; ++T) {
    std::string Name = "table" + std::to_string(T);
    if (const auto It = ExportedTables.find(T); It != ExportedTables.end())
      Name = It->second;
    else {
      uint32_t Seen = 0;
      for (const wasm::Import &I : M.Imports)
        if (I.Kind == ExternalKind::Table && Seen++ == T)
          Name = I.Name;
    }
    N.Tables.push_back(Unique(identifier(Name), "table", T));
  }
  // Allocate after the module's names so a pre-existing wasm_free, for
  // example, keeps its own identifier regardless of selection order.
  for (const auto &[Entry, Label] : N.Labels) {
    const auto Stem = "wasm_" + Label;
    auto Alias = Stem;
    for (unsigned Suffix = 2; !Used.insert(Alias).second; ++Suffix)
      Alias = Stem + "_" + std::to_string(Suffix);
    N.Functions.at(Entry) = std::move(Alias);
  }
  return N;
}

/// The carrier's image of \p M: its linear memory's active data, its
/// globals and the symbols the C writer names them by.
BinaryImage imageOf(const wasm::Module &M, llvm::ArrayRef<uint8_t> File,
                    const Names &N) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Format = BinaryFormat::ELF;
  Img.Bits = Bitness::Bits64;
  const auto Map = [&](llvm::StringRef Name, va_t VA,
                       std::vector<uint8_t> Bytes) {
    const auto Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Segment S;
    S.Name = Name.str();
    S.VA = VA;
    S.Size = Bytes.size();
    S.FileSz = Bytes.size();
    S.Flags = Flags;
    S.Data = Bytes;
    Img.Segments.push_back(std::move(S));
    Section C;
    C.Name = Name.str();
    C.SegmentName = Name.str();
    C.VA = VA;
    C.Size = Bytes.size();
    C.FileSz = Bytes.size();
    C.Flags = Flags;
    C.Data = std::move(Bytes);
    Img.Sections.push_back(std::move(C));
  };
  // Memory 0 as instantiation leaves it, each run a section: the active
  // segments' bytes, later segments over earlier ones. A memory the module
  // defines starts zero, so from its first segment to the end of its first
  // pages it is zeros under them (its static storage, `.bss`); an imported
  // memory's other bytes are the host's, which no bytes claim.
  const auto Placed = [](const DataSegment &D) {
    return D.Active && D.Memory == 0 &&
           D.Offset.What == ConstantExpr::Kind::Number && D.Size &&
           D.Size <= UINT64_MAX - D.Offset.Value;
  };
  std::vector<std::pair<uint64_t, uint64_t>> Covered;
  for (const DataSegment &D : M.Data)
    if (Placed(D))
      Covered.emplace_back(D.Offset.Value, D.Offset.Value + D.Size);
  llvm::sort(Covered);
  if (!M.ImportedMemories && !M.Memories.empty() && !M.Memories.front().Is64) {
    const uint64_t First = 0;
    const uint64_t Pages = M.Memories.front().Min * kWasmPageBytes;
    const uint64_t End =
        std::min(Pages, First + limits::pipeline::kMaxWasmMappedDataBytes);
    if (First < End)
      Covered.emplace_back(First, End);
    llvm::sort(Covered);
  }
  std::vector<std::pair<uint64_t, uint64_t>> Runs;
  for (const auto &[Low, High] : Covered)
    if (!Runs.empty() && Low <= Runs.back().second)
      Runs.back().second = std::max(Runs.back().second, High);
    else
      Runs.emplace_back(Low, High);
  // The runs that fit the mapped bytes, in address order; each segment, in
  // the module's order, goes into its run.
  std::vector<std::vector<uint8_t>> Bytes(Runs.size());
  uint64_t Mapped = 0;
  for (size_t K = 0; K < Runs.size(); ++K) {
    const uint64_t Size = Runs[K].second - Runs[K].first;
    if (Size > limits::pipeline::kMaxWasmMappedDataBytes - Mapped)
      break;
    Mapped += Size;
    Bytes[K].resize(Size);
  }
  for (const DataSegment &D : M.Data) {
    if (!Placed(D))
      continue;
    const size_t K =
        size_t(llvm::upper_bound(Runs,
                                 std::make_pair(D.Offset.Value, UINT64_MAX)) -
               Runs.begin()) -
        1;
    if (!Bytes[K].empty())
      std::copy_n(File.begin() + D.FileOffset, D.Size,
                  Bytes[K].begin() + (D.Offset.Value - Runs[K].first));
  }
  for (size_t K = 0; K < Runs.size(); ++K)
    if (!Bytes[K].empty())
      Map(".data", Runs[K].first, std::move(Bytes[K]));
  // The initial numbers of the globals the module gives one, each run of
  // them a section. An imported global's, or one a global's import sets,
  // the module does not know: no bytes claim it.
  for (uint32_t G = M.ImportedGlobals; G < M.globalCount();) {
    const auto Known = [&](uint32_t Global) {
      return M.Globals[Global - M.ImportedGlobals].Init.What ==
             ConstantExpr::Kind::Number;
    };
    if (!Known(G)) {
      ++G;
      continue;
    }
    const uint32_t First = G;
    std::vector<uint8_t> Run;
    for (; G < M.globalCount() && Known(G); ++G)
      for (unsigned B = 0; B < 8; ++B)
        Run.push_back(
            uint8_t(M.Globals[G - M.ImportedGlobals].Init.Value >> (8 * B)));
    Map(".globals", WasmLayout::globalAddress(First), std::move(Run));
  }
  // An imported global is another module's storage, as a relocatable
  // object's undefined data symbol is.
  uint32_t Imported = 0;
  for (const wasm::Import &I : M.Imports) {
    if (I.Kind != ExternalKind::Global)
      continue;
    const uint32_t G = Imported++;
    if (wasm::isNumberType(I.Global.Type))
      Img.ObjectExternDataSymbols.emplace(
          WasmLayout::globalAddress(G),
          BinaryImage::ObjectExternData{N.Globals[G],
                                        wasm::numberTypeBytes(I.Global.Type)});
  }
  for (uint32_t G = 0; G < M.globalCount(); ++G)
    Img.addSymbol(N.Globals[G], WasmLayout::globalAddress(G), 8, false);
  // Memory 0's size in pages: its minimum to start with, or, imported,
  // another module's storage.
  if (M.memory(0)) {
    std::string Pages = "memory0_pages";
    for (const wasm::Export &E : M.Exports)
      if (E.Kind == ExternalKind::Memory && E.Index == 0)
        Pages = identifier(E.Name) + "_pages";
    const va_t Address = WasmLayout::memoryPagesAddress(0);
    if (M.ImportedMemories) {
      for (const wasm::Import &I : M.Imports)
        if (I.Kind == ExternalKind::Memory) {
          Pages = identifier(I.Name) + "_pages";
          break;
        }
      Img.ObjectExternDataSymbols.emplace(
          Address, BinaryImage::ObjectExternData{Pages, 4});
    } else {
      std::vector<uint8_t> Count(4);
      for (unsigned B = 0; B < 4; ++B)
        Count[B] = uint8_t(M.Memories.front().Min >> (8 * B));
      Map(".memory", Address, std::move(Count));
      Img.addSymbol(Pages, Address, 4, false);
    }
  }
  // Each table's slots, their type identities and its size. An imported
  // table is another module's storage; a defined one starts as its active
  // element segments with constant offsets fill it. One a segment fills at
  // an offset the module does not state has no value in the C.
  for (uint32_t T = 0; T < N.Tables.size(); ++T) {
    const wasm::TableType *Table = M.table(T);
    const std::string Slots = N.Tables[T], Types = Slots + "_types",
                      Size = Slots + "_size";
    const uint64_t Elements = Table->Size.Min;
    const auto Extern = [&](llvm::StringRef Name, va_t Address,
                            uint64_t Bytes) {
      Img.ObjectExternDataSymbols.emplace(
          Address, BinaryImage::ObjectExternData{Name.str(), Bytes});
    };
    if (T < M.ImportedTables) {
      Extern(Slots, WasmLayout::tableAddress(T), 8 * Elements);
      Extern(Types, WasmLayout::tableTypesAddress(T), 4 * Elements);
      Extern(Size, WasmLayout::tableSizeAddress(T), 4);
      continue;
    }
    if (Table->Element != wasm::ValueType::FuncRef ||
        Elements > limits::pipeline::kMaxWasmMappedTableElements)
      continue;
    std::vector<std::optional<uint32_t>> Held(Elements);
    bool Known = true;
    for (const wasm::ElementSegment &E : M.Elements) {
      if (E.Placement != wasm::ElementSegment::Mode::Active || E.Table != T)
        continue;
      if (E.Offset.What != ConstantExpr::Kind::Number ||
          E.Offset.Value > Elements ||
          E.Functions.size() > Elements - E.Offset.Value) {
        Known = false;
        break;
      }
      std::copy(E.Functions.begin(), E.Functions.end(),
                Held.begin() + E.Offset.Value);
    }
    if (!Known)
      continue;
    std::vector<uint8_t> Words(8 * Elements), Identities(4 * Elements);
    for (uint64_t K = 0; K < Elements; ++K) {
      uint32_t Identity = WasmLayout::NullType;
      if (Held[K]) {
        const va_t Function = WasmLayout::functionAddress(M, *Held[K]);
        for (unsigned B = 0; B < 8; ++B)
          Words[8 * K + B] = uint8_t(Function >> (8 * B));
        Img.CodePtrRelocSlots.insert(WasmLayout::tableAddress(T) + 8 * K);
        Identity = M.TypeIdentities[*M.functionTypeIndex(*Held[K])];
      }
      for (unsigned B = 0; B < 4; ++B)
        Identities[4 * K + B] = uint8_t(Identity >> (8 * B));
    }
    std::vector<uint8_t> Count(4);
    for (unsigned B = 0; B < 4; ++B)
      Count[B] = uint8_t(Elements >> (8 * B));
    if (Elements) {
      Map(".table", WasmLayout::tableAddress(T), std::move(Words));
      Map(".table", WasmLayout::tableTypesAddress(T), std::move(Identities));
      Img.addSymbol(Slots, WasmLayout::tableAddress(T), 8 * Elements, false);
      Img.addSymbol(Types, WasmLayout::tableTypesAddress(T), 4 * Elements,
                    false);
    }
    Map(".table", WasmLayout::tableSizeAddress(T), std::move(Count));
    Img.addSymbol(Size, WasmLayout::tableSizeAddress(T), 4, false);
  }
  // The C library routines the lowering calls are the library's, not the
  // image's: only the module's own functions are its symbols.
  for (const auto &[Address, Name] : N.Functions)
    if (Address < WasmLayout::HelperBase)
      Img.addSymbol(Name, Address, 0, true);
  return Img;
}

// A protected call needs a token-returning path through each selected callee.
// Expand indirect edges by original signature, never by an initial table slot.
llvm::Expected<wasm::ExceptionFlow>
exceptionFlow(const wasm::Module &M, llvm::ArrayRef<uint8_t> File,
              const std::set<uint32_t> &Selected,
              const WasmRecoveryOptions &Options, VMInstructionBudget *Budget) {
  struct Edge {
    bool Indirect;
    uint32_t Id;
  };
  std::map<uint32_t, std::vector<Edge>> Calls;
  std::map<uint32_t, std::vector<uint32_t>> ByType;
  std::vector<Edge> Pending;
  wasm::ExceptionFlow Flow;
  if (M.TagTypes.empty() && !M.ImportedFunctions && !M.ImportedTables)
    return Flow;
  for (uint32_t F = M.ImportedFunctions; F < M.functionCount(); ++F) {
    if (!Selected.empty() && !Selected.count(F))
      continue;
    if (Options.Cancelled && Options.Cancelled())
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "WebAssembly module: recovery cancelled");
    const auto &Def = M.Functions[F - M.ImportedFunctions];
    ByType[M.TypeIdentities[Def.TypeIndex]].push_back(F);
    // Discard each decoded body after recording its edges. Bytes can rule
    // out a call but cannot identify one, since immediates may contain 0x10.
    const auto Bytes = File.slice(Def.BodyOffset, Def.BodySize);
    if (!llvm::is_contained(Bytes, 0x10) && !llvm::is_contained(Bytes, 0x11))
      continue;
    auto Code = wasm::readFunctionCode(M, File, F, Budget);
    if (!Code) {
      if (Budget && Budget->Exceeded)
        return Code.takeError();
      llvm::consumeError(Code.takeError()); // The normal pass reports refusals.
      continue;
    }
    uint32_t ProtectedUntil = 0;
    for (size_t J = 1; J < Code->Instructions.size(); ++J) {
      const auto &I = Code->Instructions[J];
      if (I.Code == 0x06) {
        ProtectedUntil = std::max(
            ProtectedUntil, I.Targets.empty() ? I.End : I.Targets.front());
        continue;
      }
      if (I.Dead || (I.Code != 0x10 && I.Code != 0x11))
        continue;
      const Edge E{I.Code == 0x11,
                   I.Code == 0x11 ? M.TypeIdentities[I.Index] : I.Index};
      Calls[F].push_back(E);
      if (J < ProtectedUntil)
        Pending.push_back(E);
    }
  }
  std::set<uint32_t> Expanded;
  while (!Pending.empty()) {
    const auto [Indirect, Id] = Pending.back();
    Pending.pop_back();
    if (Indirect) {
      if (Expanded.insert(Id).second)
        for (auto F : ByType[Id])
          Pending.push_back({false, F});
      continue;
    }
    if (Id < M.ImportedFunctions ||
        (!Selected.empty() && !Selected.count(Id)) ||
        !Flow.Relays.insert(Id).second)
      continue;
    Flow.RelayTypes.insert(
        M.TypeIdentities[M.Functions[Id - M.ImportedFunctions].TypeIndex]);
    if (auto It = Calls.find(Id); It != Calls.end())
      Pending.insert(Pending.end(), It->second.begin(), It->second.end());
  }
  return Flow;
}

llvm::Expected<WasmRecoveryResult>
recover(llvm::ArrayRef<uint8_t> File, const WasmRecoveryOptions &Options,
        const VMDocumentView<wasm::FunctionCode> *View) {
  const auto Cancelled = [&] {
    return Options.Cancelled && Options.Cancelled();
  };
  const auto CancelledError = [] {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "WebAssembly module: recovery cancelled");
  };
  auto M = wasm::parseModule(File);
  if (!M)
    return M.takeError();
  if (View)
    if (auto E = View->Begin(M->Functions.size()))
      return std::move(E);
  std::set<uint32_t> Selected(Options.Functions.begin(),
                              Options.Functions.end());
  for (const uint32_t F : Selected)
    if (F < M->ImportedFunctions || F >= M->functionCount())
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "WebAssembly module: it defines no function %u", F);
  const Names N = nameModule(*M);
  if (!Options.Named.empty()) {
    std::map<llvm::StringRef, uint32_t> Defined;
    for (uint32_t F = M->ImportedFunctions; F < M->functionCount(); ++F)
      Defined.emplace(N.label(WasmLayout::functionAddress(*M, F)), F);
    for (const std::string &Name : Options.Named) {
      const auto It = Defined.find(Name);
      if (It == Defined.end())
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "WebAssembly module: it defines no function named '%s'",
            Name.c_str());
      Selected.insert(It->second);
    }
  }
  if (!Options.ReadCode) {
    WasmRecoveryResult Listed;
    for (uint32_t F = M->ImportedFunctions; F < M->functionCount(); ++F) {
      const wasm::Function &Body = M->Functions[F - M->ImportedFunctions];
      WasmRecoveredFunction Named;
      Named.Index = F;
      Named.CodeOffset = Body.CodeOffset;
      Named.BodySize = Body.BodySize;
      Named.Entry = WasmLayout::functionAddress(*M, F);
      Named.Name = N.label(Named.Entry);
      Named.Selected = false;
      Listed.Functions.push_back(std::move(Named));
    }
    return std::move(Listed);
  }
  // Every function's signature, which a call to it binds by.
  std::map<va_t, SourceFunctionTypeHint> Hints;
  for (uint32_t F = 0; F < M->functionCount(); ++F) {
    auto ABI = wasm::carrierSignature(*M->functionType(F));
    if (!ABI) {
      llvm::consumeError(ABI.takeError());
      continue;
    }
    Hints.emplace(WasmLayout::functionAddress(*M, F), std::move(*ABI));
  }
  using Helper = WasmLayout::Helper;
  using VT = wasm::ValueType;
  for (auto H : WasmLayout::ExceptionHelpers) {
    wasm::FunctionType Type;
    if (H == Helper::TakeException)
      Type.Results = {VT::I64};
    else if (H == Helper::Resume || H == Helper::Publish)
      Type.Params = {VT::I64};
    else if (H == Helper::NewException) {
      Type.Params = {VT::I32};
      Type.Results = {VT::I64};
    } else if (H == Helper::SetPayloadBits)
      Type.Params = {VT::I64, VT::I32, VT::I64};
    else {
      Type.Params = {VT::I64, VT::I32};
      Type.Results = {H == Helper::PayloadF64   ? VT::F64
                      : H == Helper::PayloadF32 ? VT::F32
                      : H == Helper::PayloadI64 ? VT::I64
                                                : VT::I32};
    }
    auto ABI = wasm::carrierSignature(Type);
    if (!ABI)
      return ABI.takeError();
    Hints.emplace(WasmLayout::helperAddress(H), std::move(*ABI));
  }
  auto ScanBudget = View ? std::optional(View->Budget) : std::nullopt;
  auto Flow = exceptionFlow(*M, File, Selected, Options,
                            ScanBudget ? &*ScanBudget : nullptr);
  if (!Flow) {
    if (View && ScanBudget->Exceeded)
      View->Budget.Exceeded = true;
    return Flow.takeError();
  }
  const BinaryImage Img = imageOf(*M, File, N);
  WasmRecoveryResult Result;
  std::vector<HighFunc> Functions;
  bool UsesExceptionCarrier = false;
  for (uint32_t F = M->ImportedFunctions; F < M->functionCount(); ++F) {
    WasmRecoveredFunction Recovered;
    Recovered.Index = F;
    Recovered.CodeOffset = M->Functions[F - M->ImportedFunctions].CodeOffset;
    Recovered.BodySize = M->Functions[F - M->ImportedFunctions].BodySize;
    Recovered.Entry = WasmLayout::functionAddress(*M, F);
    Recovered.Name = N.label(Recovered.Entry);
    if (!Selected.empty() && !Selected.count(F)) {
      Recovered.Selected = false;
      Result.Functions.push_back(Recovered);
      continue;
    }
    if (Cancelled())
      return CancelledError();
    const auto Refuse = [&](llvm::Error E) {
      Recovered.Refusal = llvm::toString(std::move(E));
      Result.Functions.push_back(Recovered);
    };
    const auto RefuseSignature = [&] {
      auto ABI = wasm::carrierSignature(*M->functionType(F));
      Refuse(ABI ? llvm::createStringError(llvm::inconvertibleErrorCode(),
                                           "its signature has no carrier")
                 : ABI.takeError());
    };
    // The document can still list code whose signature has no carrier.
    const bool HasSignature = Hints.count(Recovered.Entry);
    if (!HasSignature && !View) {
      RefuseSignature();
      continue;
    }
    auto Code =
        wasm::readFunctionCode(*M, File, F, View ? &View->Budget : nullptr);
    if (!Code) {
      if (View && View->Budget.Exceeded)
        return Code.takeError();
      Refuse(Code.takeError());
      continue;
    }
    if (View)
      View->Decoded(*Code);
    if (!HasSignature) {
      RefuseSignature();
      continue;
    }
    auto Low = wasm::lowerFunction(*M, *Code, *Flow);
    if (!Low) {
      Refuse(Low.takeError());
      continue;
    }
    Low->Name = N.Functions.at(Recovered.Entry);
    // Each indirect call binds by the type its instruction names.
    std::map<uint64_t, uint32_t> IndirectTypes;
    for (const wasm::Instruction &I : Code->Instructions)
      if (I.Code == 0x11 && !I.Dead)
        IndirectTypes.emplace(I.Offset, I.Index);
    std::map<SourceCallOccurrenceKey, SourceCallTypeHint> Sites;
    for (const LowBlock &Block : Low->Blocks)
      for (const LowOp &Op : Block.Ops) {
        if (Op.Opcode == NdOp::CALL &&
            (Op.Inputs[0].Offset ==
                 WasmLayout::helperAddress(Helper::TakeException) ||
             Op.Inputs[0].Offset ==
                 WasmLayout::helperAddress(Helper::NewException)))
          UsesExceptionCarrier = true;
        if (Op.Opcode != NdOp::INDIR_CALL)
          continue;
        const auto Site = sourceCallOccurrenceKey(Op, Arch::AArch64);
        const auto Type = IndirectTypes.find(WasmLayout::codeOffset(Op.Addr));
        if (!Site || Type == IndirectTypes.end())
          continue;
        auto ABI = wasm::carrierSignature(M->Types[Type->second]);
        if (!ABI) {
          llvm::consumeError(ABI.takeError());
          continue;
        }
        SourceCallTypeHint Hint;
        Hint.CallKind = SourceCallTypeHint::Kind::Analyst;
        Hint.AnalystSite = *Site;
        Hint.Signature = std::move(*ABI);
        Sites.emplace(*Site, std::move(Hint));
      }
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceEntryTypeHints(&Hints);
    Converter.setSourceCalleeTypeHints(&Hints);
    Converter.setSourceCallSiteHints(&Sites);
    auto Med = Converter.convert(*Low, Arch::AArch64);
    Med.SourceTypeHint = Hints.at(Low->Entry);
    inferMedTypes(Med, Arch::AArch64);
    recoverCallAbi(Med, Arch::AArch64, N.Functions);
    // The resume boundary has no successor. Carry that fact into the
    // source declaration as well, so compiled C cannot fall through it.
    for (auto &Block : Med.Blocks)
      for (auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.DoesNotReturn && Op.NumInputs &&
            Op.Inputs[0].isConst() &&
            Op.Inputs[0].ConstVal ==
                WasmLayout::helperAddress(Helper::Resume) &&
            Op.SourceCallHint && !Op.SourceCallHint->DoesNotReturn) {
          auto Hint = std::make_shared<SourceCallTypeHint>(*Op.SourceCallHint);
          Hint->DoesNotReturn = true;
          Op.SourceCallHint = std::move(Hint);
        }
    MedToHighConverter High;
    High.setFuncNames(&N.Functions);
    if (View)
      observeVMFunction(High, Med.Entry, View->Observations);
    Functions.push_back(High.convert(Med, Arch::AArch64));
    Result.Functions.push_back(Recovered);
  }
  if (Cancelled())
    return CancelledError();
  CEmitterOptions Emit;
  Emit.TheArch = Arch::AArch64;
  Emit.Format = BinaryFormat::ELF;
  Emit.Image = &Img;
  if (View)
    Emit.SourceMap = &View->Sources;
  // The module is one program: a main C rejects steps aside. The carrier's
  // machine is not the program's.
  Emit.WholeProgram = true;
  Emit.PortableCarrier = true;
  llvm::raw_string_ostream OS(Result.Source);
  if (UsesExceptionCarrier)
    OS << "/* WASM exception analysis ABI: new_exception creates a token, "
          "set_payload_bits stores each scalar.\n"
          "   publish returns it to the caller. take_exception consumes it "
          "before the result is used (0 on success).\n"
          "   Resume propagates an uncaught exception to the host. Traps never "
          "return. */\n";
  if (!HighCEmitter().emit(Functions, OS, Emit))
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "WebAssembly module: C emission failed");
  OS.flush();
  if (View) {
    // Keep the C identifiers through emission. A document identifies each
    // definition by module index, so its label need not be a C identifier
    // or unique. Prefer the name section over the first nonempty export.
    const auto Label = [&](uint32_t Index, const std::string &Name) {
      if (Index >= M->ImportedFunctions && !Name.empty())
        Result.Functions[Index - M->ImportedFunctions].Name = Name;
    };
    for (const auto &E : llvm::reverse(M->Exports))
      if (E.Kind == ExternalKind::Function)
        Label(E.Index, E.Name);
    for (const auto &[Index, Name] : M->FunctionNames)
      Label(Index, Name);
  }
  return std::move(Result);
}

} // namespace

llvm::Expected<WasmRecoveryResult>
recoverWasmSource(llvm::ArrayRef<uint8_t> File,
                  const WasmRecoveryOptions &Options) {
  return recover(File, Options, nullptr);
}

llvm::Expected<WasmRecoveryResult>
recoverWasmDocument(llvm::ArrayRef<uint8_t> File,
                    const VMDocumentView<wasm::FunctionCode> &View) {
  WasmRecoveryOptions Options;
  Options.Cancelled = View.Cancelled;
  return recover(File, Options, &View);
}

} // namespace neverd

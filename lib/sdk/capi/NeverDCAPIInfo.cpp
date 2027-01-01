//===- NeverDCAPIInfo.cpp - C API: binary information queries -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Information panels for loaded images and address resolution.
///
//===----------------------------------------------------------------------===//

#include "FunctionDeclaration.h"
#include "FunctionListStream.h"
#include "FunctionSelector.h"
#include "ImageFunctions.h"
#include "ImportSlots.h"
#include "InstructionFlow.h"
#include "JSONText.h"
#include "KernelTextExport.h"
#include "LibraryPresentation.h"
#include "ProcessorImage.h"
#include "SessionImpl.h"
#include "UnwindSigningJSON.h"

#include "neverd/backend/c/dialect/SourceDialect.h"
#include "neverd/evm/bytecode/EVMBytecode.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/ExceptionCommon.h"
#include "neverd/loader/ExceptionEncoding.h"
#include "neverd/loader/ExceptionFunction.h"
#include "neverd/loader/FunctionNames.h"
#include "neverd/loader/ImageProfile.h"
#include "neverd/loader/InputDigest.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/LinuxKernelBuild.h"
#include "neverd/loader/LinuxKernelConfig.h"
#include "neverd/loader/LinuxKernelExports.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/LinuxModuleImports.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/loader/StringLiteralSymbols.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/sbf/analysis/SBFAnalyzer.h"
#include "neverd/sdk/Limits.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/ProjectFiles.h"
#include "neverd/support/SHA256.h"
#include "neverd/support/StringScan.h"
#include "neverd/types/BTFKernelInfo.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/CRC.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MD5.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <utility>

using namespace neverd;
using namespace neverd::sdk;

namespace {

// The EFI directory, if present, retains its ordinary ordinals. For kernels
// without one, project verified code exports only while answering a query.
llvm::ArrayRef<Export> inspectionExports(const BinaryImage &Image,
                                         std::vector<Export> &Storage,
                                         std::optional<va_t> Address = {}) {
  const auto Entries = linuxArm64TextExports(Image, Address);
  if (Entries.empty())
    return Image.Exports;
  Storage.reserve(Entries.size());
  for (const auto &E : Entries)
    Storage.push_back({E.Name.str(), 0, E.Address});
  return Storage;
}

int64_t inspectionExportCount(const BinaryImage &Image) {
  return static_cast<int64_t>(Image.Exports.size() +
                              linuxArm64TextExports(Image).size());
}

/// Add the name C code calls the import \p Symbol by, when its format's
/// decoration makes that differ from the symbol (Mach-O `_printf`).
void addCName(llvm::json::Object &Row, llvm::StringRef Symbol,
              const BinaryImage &Img) {
  const llvm::StringRef CName = cNameOfSymbol(Symbol, Img.Format, Img.Arch);
  if (CName != Symbol)
    Row["c_name"] = jsonSafeText(CName);
}

bool hasMainEntryPoint(const BinaryImage &Img) {
  return Img.Entry != 0 || Img.Format == BinaryFormat::Raw ||
         Img.Arch == Arch::EVM;
}

/// Render one compiler trailer. The whole point of reporting a trailer is that
/// it says who built the contract, so the version and the source address are
/// named rather than left as an opaque byte count.
llvm::json::Object describeContractMetadata(const evm::ContractMetadata &Meta) {
  llvm::json::Object Trailer;
  Trailer["container"] = evm::metadataContainerName(Meta.Container);
  Trailer["offset"] = static_cast<int64_t>(Meta.Offset);
  Trailer["size"] = static_cast<int64_t>(Meta.Size);
  Trailer["language"] = evm::metadataLanguageName(Meta.language());
  if (std::string Version = Meta.compilerVersion(); !Version.empty())
    Trailer["compiler_version"] = std::move(Version);
  if (const evm::MetadataEntry *Hash = Meta.sourceHash()) {
    llvm::json::Object Source;
    Source["kind"] = Hash->Key;
    Source["value"] = llvm::toHex(Hash->Value.Bytes, /*LowerCase=*/true);
    Trailer["source_hash"] = std::move(Source);
  }

  llvm::json::Array Keys;
  for (const evm::MetadataEntry &Entry : Meta.Entries)
    Keys.push_back(Entry.Key);
  Trailer["keys"] = std::move(Keys);

  // A sequence footer describes the runtime code the constructor returns,
  // which is a layout no other part of the input states.
  for (const evm::MetadataSequenceEntry &Entry : Meta.Sequence) {
    if (Entry.Value.Kind != evm::MetadataValueKind::Unsigned)
      continue;
    Trailer[Entry.Element->Name] = static_cast<int64_t>(Entry.Value.Unsigned);
  }
  if (const evm::MetadataSequenceEntry *Integrity =
          Meta.find(evm::MetadataSequenceElement::IntegrityHash))
    Trailer[Integrity->Element->Name] =
        llvm::toHex(Integrity->Value.Bytes, /*LowerCase=*/true);
  return Trailer;
}

llvm::json::Object describeEVMImage(const evm::ImageMetadata &Meta) {
  llvm::json::Object EVM;
  const evm::BytecodeContainerInfo &Container =
      evm::getBytecodeContainerInfo(Meta.Container);
  EVM["source"] = evm::bytecodeSourceName(Meta.Source);
  EVM["container"] = Container.Name;
  EVM["hardfork"] = evm::hardforkName(Meta.Fork);
  EVM["runtime_extracted"] = Meta.RuntimeExtracted;
  EVM["metadata_stripped"] = Meta.MetadataStripped;
  if (!Container.EIP.empty())
    EVM["container_eip"] = Container.EIP;
  // Whether the marker means anything at the fork being analyzed is a separate
  // fact from what the bytes say, and both are worth reporting.
  if (std::optional<evm::Hardfork> Activated =
          evm::bytecodeContainerActivation(Meta.Container)) {
    EVM["container_activated_at"] = evm::hardforkName(*Activated);
    EVM["container_active"] = evm::hardforkAtLeast(Meta.Fork, *Activated);
  }
  if (!Meta.DelegateTarget.empty())
    EVM["delegate_target"] =
        "0x" + llvm::toHex(Meta.DelegateTarget, /*LowerCase=*/true);
  if (Meta.InputMetadata)
    EVM["input_metadata"] = describeContractMetadata(*Meta.InputMetadata);
  if (Meta.RuntimeMetadata)
    EVM["runtime_metadata"] = describeContractMetadata(*Meta.RuntimeMetadata);
  return EVM;
}

} // namespace

llvm::json::Object Session::functionIdentity(va_t Entry) const {
  const auto At =
      std::lower_bound(Functions.begin(), Functions.end(), Entry,
                       [](const auto &F, va_t E) { return F.Entry < E; });
  if (At == Functions.end() || At->Entry != Entry)
    return {};
  const auto &F = *At;
  std::string Display =
      F.Origin == NameOrigin::User ? F.Name : demangledName(F.Name);
  llvm::json::Array Annotations;
  const sigs::LibraryRecognition *Whole = nullptr;
  bool Ambiguous = false;
  const bool Current = PipeRan && PipeResult.Success &&
                       PipelineFeatureGeneration == SigDB.featureGeneration();
  const auto Indexed = PipeResult.LibraryRecognitionsByFunction.find(Entry);
  const bool Analyzed =
      Current && Indexed != PipeResult.LibraryRecognitionsByFunction.end();
  if (Analyzed)
    for (size_t Index : Indexed->second) {
      const auto &R = PipeResult.LibraryRecognitions[Index];
      Annotations.push_back(libraryRecognitionJSON(R));
      if (R.Scope == sigs::LibraryFeatureScope::WholeFunction) {
        Ambiguous |= Whole != nullptr;
        Whole = &R;
      }
    }
  const bool AnnotatedDisplay =
      Whole && !Ambiguous && F.Origin < NameOrigin::Stated;
  if (AnnotatedDisplay)
    Display = Whole->DisplayName;
  const char *State =
      SigDB.featurePacks().empty() ? "disabled"
      : !Analyzed                  ? "pending"
      : PipeResult.LibraryRecognitionBudgetExhausted.contains(Entry)
          ? "budget-exhausted"
      : Annotations.empty() ? "no-match"
                            : "matched";
  return llvm::json::Object{{"name", jsonSafeText(F.Name)},
                            {"display_name", jsonSafeText(Display)},
                            {"linkage_name", jsonSafeText(F.LinkageName)},
                            {"name_origin", nameOriginText(F.Origin)},
                            {"display_origin", AnnotatedDisplay
                                                   ? "recognition"
                                                   : nameOriginText(F.Origin)},
                            {"linkage_origin", nameOriginText(F.LinkageOrigin)},
                            {"addr", vaHex(Entry)},
                            {"size", static_cast<int64_t>(F.Size)},
                            {"recognition_state", State},
                            {"library_annotations", std::move(Annotations)}};
}

namespace {

class FunctionListStream : public llvm::raw_ostream {
  NeverDFunctionListWrite Write;
  void *Context;
  uint64_t Position = 0;

  void write_impl(const char *Data, size_t Size) override {
    Write(Context, Data, Size);
    Position += Size;
  }

  uint64_t current_pos() const override { return Position; }

public:
  FunctionListStream(NeverDFunctionListWrite Write, void *Context)
      : Write(Write), Context(Context) {}
  ~FunctionListStream() override { flush(); }
};

} // namespace

extern "C" void nd_cli_stream_function_list_json(neverd_session_t Sess,
                                                 NeverDFunctionListWrite Write,
                                                 void *Context) {
  FunctionListStream Output(Write, Context);
  llvm::json::OStream JSON(Output);
  JSON.arrayBegin();
  auto *S = toSession(Sess);
  if (S && S->Loaded && S->synchronizeFunctions()) {
    const auto Count = static_cast<int>(S->Functions.size());
    for (int I = 0; I < Count; ++I) {
      const auto &F = S->Functions[I];
      auto Row = S->functionIdentity(F.Entry);
      Row["type"] = "function";
      // Match the historical index-based CLI getters, including the C
      // string name and signed size, without crossing the ABI for each field.
      Row["name"] = jsonSafeText(F.Name.c_str());
      Row["addr"] = vaHex(F.Entry);
      Row["size"] = static_cast<int64_t>(
          static_cast<int>(S->listedFunctionDisplaySize(F.Entry)));
      JSON.value(std::move(Row));
    }
  }
  JSON.arrayEnd();
  Output << "\n";
}

extern "C" void nd_cli_visit_function_list_text(neverd_session_t Sess,
                                                NeverDFunctionTextRow Row,
                                                void *Context) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !S->synchronizeFunctions())
    return;
  const auto Count = static_cast<int>(S->Functions.size());
  for (int I = 0; I < Count; ++I) {
    const auto &F = S->Functions[I];
    const auto Identity = S->functionIdentity(F.Entry);
    const auto Display = Identity.getString("display_name");
    const std::string Name = Display ? Display->str() : F.Name;
    Row(Context, F.Entry,
        static_cast<int>(S->listedFunctionDisplaySize(F.Entry)), Name.c_str());
  }
}

// ===--------------------------------------------------------------------===//
// Info panels (JSON)
// ===--------------------------------------------------------------------===//

const char *neverd_imports_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr(std::string("[]"));

  // Executable veneers forwarding to each import: exact registrations, and
  // function entries inside import-stub machinery whose thunk decodes to one.
  const auto &Imports = S->Img.Imports;
  std::vector<std::vector<va_t>> Stubs(Imports.size());
  const auto NoteStub = [&](va_t Addr, const Import *Imp) {
    if (!Imp || Imp < Imports.data() || Imp >= Imports.data() + Imports.size())
      return;
    auto &List = Stubs[static_cast<size_t>(Imp - Imports.data())];
    if (llvm::find(List, Addr) == List.end())
      List.push_back(Addr);
  };
  for (const auto &[Addr, Index] : S->Img.ImportStubIndices)
    if (Index < Imports.size())
      NoteStub(Addr, &Imports[Index]);
  if (S->synchronizeFunctions())
    for (const auto &F : S->Functions)
      if (S->Img.isImportStubAt(F.Entry))
        NoteStub(F.Entry, S->Img.findImportStubAt(F.Entry));

  llvm::json::Array Arr;
  for (size_t I = 0; I < Imports.size(); ++I) {
    const auto &Imp = Imports[I];
    llvm::json::Object Obj;
    Obj["module"] = jsonSafeText(Imp.Module);
    Obj["name"] = jsonSafeText(Imp.Name);
    addCName(Obj, Imp.Name, S->Img);
    Obj["ordinal"] = static_cast<int64_t>(Imp.Ordinal);
    Obj["iat_addr"] = vaHex(Imp.IATAddr);
    llvm::sort(Stubs[I]);
    llvm::json::Array StubArr;
    for (va_t Addr : Stubs[I])
      StubArr.push_back(vaHex(Addr));
    Obj["stubs"] = std::move(StubArr);
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

std::map<va_t, ImportAddressSlot>
neverd::sdk::importAddressSlots(const BinaryImage &Img) {
  const auto Collection = Img.collectImportStorageSlots();
  std::map<va_t, ImportAddressSlot> Slots;
  std::set<va_t> Conflicts(Collection.Conflicts.begin(),
                           Collection.Conflicts.end());
  const auto Note = [&](va_t Addr, const std::string &Name, int64_t Addend) {
    if (Name.empty())
      return;
    auto [It, Inserted] =
        Slots.try_emplace(Addr, ImportAddressSlot{Name, Addend});
    if (!Inserted && (It->second.Name != Name || It->second.Addend != Addend))
      Conflicts.insert(Addr);
  };
  for (const auto &[Addr, Slot] : Collection.Slots)
    Note(Addr, Slot.Name, Slot.Addend);
  if (Img.Format == BinaryFormat::ELF && !Img.IsRelocatable)
    for (const auto &Rel : Img.Relocations)
      if (elf_loader::isELFSlotBinding(Img.Arch, Rel.Type))
        Note(Rel.Address, Rel.SymbolName, Rel.Addend);
  for (va_t Addr : Conflicts)
    Slots.erase(Addr);
  return Slots;
}

const char *neverd_import_slots_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return dupStr(std::string("[]"));
  llvm::json::Array Arr;
  for (const auto &[Addr, Slot] : importAddressSlots(S->Img)) {
    llvm::json::Object Obj{{"addr", vaHex(Addr)},
                           {"name", jsonSafeText(Slot.Name)},
                           {"addend", Slot.Addend}};
    addCName(Obj, Slot.Name, S->Img);
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

const char *neverd_unwind_frame_json(neverd_session_t Sess,
                                     neverd_va_t Address) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return dupStr(std::string("null"));
  const ExceptionFunction *F = S->Img.ExceptionMetadata.findFunction(Address);
  if (!F || !F->CodeRange.isValid())
    return dupStr(std::string("null"));
  // A primary record's frame spans the chained fragments that continue its
  // body, which its handler governs.
  const va_t End = F->Kind == RuntimeFunctionKind::Chained ? F->CodeRange.End
                                                           : F->contiguousEnd();
  llvm::json::Object Obj{{"begin", vaHex(F->CodeRange.Begin)},
                         {"end", vaHex(End)},
                         {"encoding", getExceptionEncodingName(F->Encoding)},
                         {"language_data", F->hasLanguageTable()}};
  if (!F->PersonalityName.empty())
    Obj["personality"] = jsonSafeText(F->PersonalityName);
  if (S->Img.Arch == Arch::AArch64)
    Obj[unwind_json::kReturnAddress] =
        unwindSigningJSON(analyzeAArch64UnwindSigning(S->Img, *F, Address));
  return dupStr(jsonToString(llvm::json::Value(std::move(Obj))));
}

const char *neverd_function_chunks_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return dupStr(std::string("[]"));
  llvm::json::Array Arr;
  for (const auto &Chunk : S->Img.ExceptionMetadata.outlyingChunks())
    Arr.push_back(llvm::json::Object{{"begin", vaHex(Chunk.Range.Begin)},
                                     {"end", vaHex(Chunk.Range.End)},
                                     {"function", vaHex(Chunk.Function)}});
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

template <typename Query>
static int findKernelText(neverd_session_t Sess, const char *Name,
                          neverd_va_t *Entry, Query Read) {
  const auto *S = toSession(Sess);
  if (!S || !S->Loaded || !Entry)
    return 0;
  if (!Name)
    return !Read(S->Img, *Entry).empty();
  for (const auto &Label : Read(S->Img, std::nullopt))
    if (Label.Name == Name) {
      *Entry = Label.Address;
      return 1;
    }
  return 0;
}

extern "C" neverd_va_t nd_cli_function_address(neverd_session_t Sess,
                                               neverd_va_t Address) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return Address;
  const auto Code = thumbFunctionAddress(S->Img, Address);
  if (!Code)
    return Address;
  // On a cartridge or a stripped image, functions may first appear in the
  // detector's list. Use the same list for either spelling of an entry.
  if (neverd_func_find_by_addr(Sess, *Code) >= 0 ||
      (neverd_session_discover_functions(Sess) >= 0 &&
       neverd_func_find_by_addr(Sess, *Code) >= 0))
    return *Code;
  return Address;
}

extern "C" int nd_find_kernel_text_export(neverd_session_t Sess,
                                          const char *Name,
                                          neverd_va_t *Entry) {
  return findKernelText(Sess, Name, Entry, linuxArm64TextExports);
}

extern "C" int nd_find_kernel_text_definition(neverd_session_t Sess,
                                              const char *Name,
                                              neverd_va_t *Entry) {
  return findKernelText(Sess, Name, Entry, linuxArm64TextDefinitions);
}

const char *neverd_exports_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr(std::string("[]"));

  // Stream in the sorted key order a json::Object prints.
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  J.array([&] {
    std::vector<Export> Storage;
    for (const auto &Exp : inspectionExports(S->Img, Storage))
      J.object([&] {
        J.attribute("addr", vaHex(Exp.Addr));
        J.attribute("name", jsonSafeText(Exp.Name));
        J.attribute("ordinal", static_cast<int64_t>(Exp.Ordinal));
      });
  });
  OS.flush();
  return dupStr(Buf);
}

const char *neverd_segments_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr(std::string("[]"));

  llvm::json::Array Arr;
  for (const auto &Seg : S->Img.Segments) {
    llvm::json::Object Obj;
    Obj["name"] = jsonSafeText(Seg.Name);
    Obj["va"] = vaHex(Seg.VA);
    Obj["size"] = vaHex(Seg.Size);
    std::string Flags;
    Flags += Seg.isReadable() ? 'R' : '-';
    Flags += Seg.isWritable() ? 'W' : '-';
    Flags += Seg.isExecutable() ? 'X' : '-';
    Obj["flags"] = Flags;
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

const char *neverd_strings_json(neverd_session_t Sess, int MinLength) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr(std::string("[]"));

  unsigned MinLen = MinLength > 0 ? static_cast<unsigned>(MinLength)
                                  : kDefaultStringMinLength;
  // Streamed in the sorted key order a json::Object prints.
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  J.array([&] {
    for (const auto &Seg : S->Img.Segments) {
      if (Seg.isExecutable())
        continue;
      const uint8_t *Data = Seg.Data.data();
      size_t Len = Seg.Data.size();
      size_t RunStart = 0, RunLen = 0;
      for (size_t I = 0; I <= Len; ++I) {
        uint8_t B = (I < Len) ? Data[I] : 0;
        bool IsPrintable = (B >= 0x20 && B < 0x7F) || B == '\t' || B == '\n';
        if (IsPrintable) {
          if (RunLen == 0)
            RunStart = I;
          ++RunLen;
        } else {
          if (RunLen >= MinLen && B == 0)
            J.object([&] {
              J.attribute("addr", vaHex(Seg.VA + RunStart));
              J.attribute("length", static_cast<int64_t>(RunLen));
              J.attribute(
                  "value",
                  llvm::StringRef(
                      reinterpret_cast<const char *>(Data + RunStart), RunLen));
            });
          RunLen = 0;
        }
      }
    }
  });
  OS.flush();
  return dupStr(Buf);
}

/// One row of neverd_strings_ex_json(), keys in the order a json::Object
/// prints them.
static void writeStringRow(llvm::json::OStream &J, const ImageString &String) {
  J.object([&] {
    J.attribute("addr", vaHex(String.Address));
    J.attribute("chars", static_cast<int64_t>(String.Chars));
    J.attribute("encoding", strings::encodingName(String.Kind));
    J.attribute("length", static_cast<int64_t>(String.Bytes));
    if (String.Literal)
      J.attribute("literal", true);
    J.attribute("value", String.Text);
  });
}

const char *neverd_strings_ex_json(neverd_session_t Sess,
                                   const char *OptionsJson) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded)
    return dupStr(std::string("[]"));
  strings::ScanOptions Options;
  if (const auto Error = parseStringOptions(OptionsJson, Options);
      !Error.empty()) {
    S->setError(Error);
    return nullptr;
  }
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  J.array([&] {
    for (const ImageString &String : imageStrings(*S, Options))
      writeStringRow(J, String);
  });
  OS.flush();
  return dupStr(Buf);
}

const char *neverd_strings_page_json(neverd_session_t Sess,
                                     const char *OptionsJson,
                                     neverd_va_t FirstAddr, int MaxRows) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  strings::ScanOptions Options;
  if (const auto Error = parseStringOptions(OptionsJson, Options);
      !Error.empty()) {
    S->setError(Error);
    return nullptr;
  }
  const size_t Limit =
      static_cast<size_t>(std::clamp(MaxRows, 1, kMaxStringRowsPerPage));
  // The scan runs once per options; a page reads it from its cursor.
  static const std::vector<ImageString> None;
  const auto &Strings = S->Loaded ? imageStrings(*S, Options) : None;
  const auto Begin =
      std::lower_bound(Strings.begin(), Strings.end(), FirstAddr,
                       [](const ImageString &String, va_t Value) {
                         return String.Address < Value;
                       });
  // A page never splits the strings that start at one address.
  auto End = Begin;
  for (size_t Count = 0; End != Strings.end(); ++End, ++Count)
    if (Count >= Limit && End->Address != std::prev(End)->Address)
      break;
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  J.object([&] {
    J.attribute("next_addr", End != Strings.end()
                                 ? llvm::json::Value(vaHex(End->Address))
                                 : llvm::json::Value(nullptr));
    J.attributeArray("strings", [&] {
      for (auto It = Begin; It != End; ++It)
        writeStringRow(J, *It);
    });
  });
  OS.flush();
  return dupStr(Buf);
}

const char *neverd_string_at(neverd_session_t Sess, neverd_va_t Addr,
                             const char *OptionsJson) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  strings::ScanOptions Options;
  Options.MinLength = 1;
  if (const auto Error = parseStringOptions(OptionsJson, Options);
      !Error.empty()) {
    S->setError(Error);
    return nullptr;
  }
  // A string that does not end within this many bytes is not read.
  const Segment *Seg = S->Img.getSegmentFor(Addr);
  const uint64_t Offset = Seg && Addr >= Seg->VA ? Addr - Seg->VA : 0;
  if (!Seg || Addr < Seg->VA || Offset >= Seg->Data.size()) {
    S->setError("no initialized data at " + vaHex(Addr));
    return nullptr;
  }
  const llvm::ArrayRef<uint8_t> Bytes(
      Seg->Data.data() + Offset,
      std::min<size_t>(kStringSearchWindowBytes,
                       Seg->Data.size() - static_cast<size_t>(Offset)));
  std::optional<strings::FoundString> First = strings::scanAt(Bytes, Options);
  if (!First) {
    S->setError("no string starts at " + vaHex(Addr));
    return nullptr;
  }
  llvm::json::Object Row{
      {"addr", vaHex(Addr)},
      {"chars", static_cast<int64_t>(First->Chars)},
      {"encoding", strings::encodingName(First->Kind)},
      {"length", static_cast<int64_t>(First->Bytes)},
      {"unit", static_cast<int64_t>(strings::encodingUnitBytes(First->Kind))},
      {"value", std::move(First->Text)}};
  return dupStr(jsonToString(llvm::json::Value(std::move(Row))));
}

const char *neverd_string_encodings_json(void) {
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  const strings::ScanOptions Defaults;
  J.array([&] {
    for (unsigned I = 0;; ++I) {
      const auto Encoding = static_cast<strings::Encoding>(I);
      if (strings::encodingName(Encoding).empty())
        break;
      J.object([&] {
        J.attribute("default",
                    (Defaults.Encodings & strings::encodingBit(Encoding)) != 0);
        J.attribute("legacy", strings::isLegacyEncoding(Encoding));
        J.attribute("name", strings::encodingName(Encoding));
        J.attribute("spelling", strings::encodingSpelling(Encoding));
        J.attribute("unit",
                    static_cast<int64_t>(strings::encodingUnitBytes(Encoding)));
      });
    }
  });
  OS.flush();
  return dupStr(Buf);
}

const char *neverd_fold_case(const char *Text) {
  return Text ? dupStr(strings::foldCase(Text)) : nullptr;
}

const char *neverd_demangle(const char *Name) {
  return Name ? dupStr(demangledName(Name)) : nullptr;
}

const char *neverd_decode_text_json(const unsigned char *Bytes, int Size,
                                    const char *Encoding) {
  const auto Kind = Encoding ? strings::encodingNamed(Encoding) : std::nullopt;
  if (!Kind || Size < 0 || Size > kMaxDecodedTextBytes || (Size && !Bytes))
    return nullptr;
  std::vector<std::optional<std::string>> Cells(static_cast<size_t>(Size));
  strings::decode(
      llvm::ArrayRef<uint8_t>(Bytes, static_cast<size_t>(Size)), *Kind,
      [&](const strings::DecodedCharacter &Character) {
        std::string Text;
        bool Shown = Character.Codes > 0;
        for (unsigned I = 0; I < Character.Codes; ++I) {
          // A combining mark shows with the letter before it.
          Shown &= I > 0 || strings::isShownCharacter(Character.Code[I]);
          char Buffer[UNI_MAX_UTF8_BYTES_PER_CODE_POINT];
          char *End = Buffer;
          llvm::ConvertCodePointToUTF8(Character.Code[I], End);
          Text.append(Buffer, End);
        }
        const uint64_t Last = std::min<uint64_t>(
            Cells.size(), Character.Offset + Character.Bytes);
        if (Shown)
          Cells[Character.Offset] = std::move(Text);
        for (uint64_t I = Character.Offset + 1; Shown && I < Last; ++I)
          Cells[I] = std::string();
      });
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  J.object([&] {
    J.attributeArray("cells", [&] {
      for (const auto &Cell : Cells)
        if (Cell)
          J.value(*Cell);
        else
          J.value(nullptr);
    });
  });
  OS.flush();
  return dupStr(Buf);
}

const char *neverd_sections_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr("[]");

  llvm::json::Array Arr;
  for (const auto &Sec : S->Img.Sections) {
    llvm::json::Object Obj;
    Obj["name"] = jsonSafeText(Sec.Name);
    Obj["segment"] = jsonSafeText(Sec.SegmentName);
    Obj["va"] = vaHex(Sec.VA);
    Obj["size"] = static_cast<int64_t>(Sec.Size);
    Obj["file_off"] = static_cast<int64_t>(Sec.FileOff);
    Obj["file_sz"] = static_cast<int64_t>(Sec.FileSz);
    // Analysis sections and decoded processor mirrors own initialized
    // bytes without original-file backing.
    // Keep file_sz zero and state their materialization independently.
    if ((S->Processor && !Sec.FileSz) ||
        std::any_of(S->AnalysisSections.begin(), S->AnalysisSections.end(),
                    [&](const auto &Record) {
                      return Record.getAsObject()->getString("name") ==
                             Sec.Name;
                    }))
      Obj["materialized_sz"] = static_cast<int64_t>(Sec.Data.size());
    std::string Flags;
    Flags += Sec.isReadable() ? 'R' : '-';
    Flags += Sec.isWritable() ? 'W' : '-';
    Flags += Sec.isExecutable() ? 'X' : '-';
    Obj["flags"] = Flags;
    Obj["alignment"] = static_cast<int64_t>(Sec.Alignment);
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

/// One symbol row, in the key order a json::Object prints. A user's name
/// replaces the symbol's. \p Literal marks a name that spells a string
/// literal rather than an object.
static void writeSymbolRow(llvm::json::OStream &J, va_t Addr,
                           llvm::StringRef Name, uint64_t Size, bool Literal) {
  J.object([&] {
    J.attribute("addr", vaHex(Addr));
    if (Literal)
      J.attribute("literal", true);
    J.attribute("name", jsonSafeText(Name));
    J.attribute("size", static_cast<int64_t>(Size));
  });
}

/// Bytes one symbol row adds. jsonSafeText can escape every byte, so the
/// estimate is the expanded spelling plus the fixed keys.
static size_t symbolRowBytes(llvm::StringRef Name, bool Literal) {
  return Name.size() * 6 + (Literal ? 80 : 64);
}

/// The symbols as rows, streamed in the sorted key order a json::Object
/// prints (building an object tree per symbol costs more than reading the
/// symbols).  The user's names replace the symbols' and name, in a row of
/// their own, an address no symbol names; \p Data keeps data alone.
static const char *symbolRows(Session &S, bool Data) {
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  llvm::json::OStream J(OS);
  std::set<va_t> Renamed;
  J.array([&] {
    for (const auto &Sym : S.Img.Symbols) {
      // A section's own symbol names nothing (Symbol::IsSection).
      if (Sym.IsSection || (Data && Sym.IsFunc))
        continue;
      const auto Rename = S.Renames.find(Sym.Addr);
      if (Rename == S.Renames.end()) {
        writeSymbolRow(J, Sym.Addr, Sym.Name, Sym.Size,
                       isStringLiteralName(Sym.Name));
        continue;
      }
      Renamed.insert(Sym.Addr);
      writeSymbolRow(J, Sym.Addr, Rename->second, Sym.Size, false);
    }
    for (const auto &[Addr, Name] : S.Renames) {
      if (Renamed.count(Addr) ||
          (Data && llvm::any_of(S.Functions, [&](const auto &F) {
             return F.Entry == Addr;
           })))
        continue;
      writeSymbolRow(J, Addr, Name, 0, false);
    }
  });
  OS.flush();
  return dupStr(Buf);
}

/// A rename neverd_data_symbols_json lists on its own: no data symbol
/// carries it, and it does not name a function.
static bool dataRenameStandsAlone(const Session &S, va_t Addr) {
  for (const auto &Sym : S.Img.Symbols)
    if (Sym.Addr == Addr && !Sym.IsSection && !Sym.IsFunc)
      return false;
  return llvm::none_of(S.Functions,
                       [&](const auto &F) { return F.Entry == Addr; });
}

const char *neverd_symbols_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr("[]");
  return symbolRows(*S, false);
}

const char *neverd_data_symbols_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr("[]");
  return symbolRows(*S, true);
}

const char *neverd_data_symbols_page_json(neverd_session_t Sess, uint64_t First,
                                          int MaxRows) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded)
    return dupStr("{\"next\":null,\"symbols\":[]}");
  const size_t Limit =
      static_cast<size_t>(std::clamp(MaxRows, 1, kMaxDataSymbolRowsPerPage));
  const size_t SymbolCount = S->Img.Symbols.size();
  // A cursor below the symbol count is a symbol index. At or past it, the
  // distance is how many standalone renames earlier pages already listed.
  uint64_t Index = First;
  size_t Emitted = 0;
  size_t Used = 2;
  std::string Symbols;
  llvm::raw_string_ostream SymbolOS(Symbols);
  llvm::json::OStream J(SymbolOS);
  bool Stopped = false;
  uint64_t Next = 0;
  const auto Accept = [&](va_t Addr, llvm::StringRef Name, uint64_t Size,
                          bool Literal) {
    const size_t Bytes = symbolRowBytes(Name, Literal);
    if (Bytes > kMaxDataSymbolPageBytes) {
      S->setError("data symbol exceeds the page budget");
      return false;
    }
    if (Emitted && Used + Bytes > kMaxDataSymbolPageBytes)
      return false;
    writeSymbolRow(J, Addr, Name, Size, Literal);
    Used += Bytes;
    ++Emitted;
    return true;
  };
  const auto StopAt = [&](uint64_t Cursor) {
    Stopped = true;
    Next = Cursor;
  };
  J.array([&] {
    while (Index < SymbolCount && Emitted < Limit) {
      const auto &Sym = S->Img.Symbols[static_cast<size_t>(Index)];
      if (Sym.IsSection || Sym.IsFunc) {
        ++Index;
        continue;
      }
      const auto Rename = S->Renames.find(Sym.Addr);
      const bool Renamed = Rename != S->Renames.end();
      if (!Accept(Sym.Addr,
                  Renamed ? llvm::StringRef(Rename->second) : Sym.Name,
                  Sym.Size, Renamed ? false : isStringLiteralName(Sym.Name))) {
        StopAt(Index);
        return;
      }
      ++Index;
    }
    if (!S->LastError.empty())
      return;
    if (Emitted >= Limit) {
      if (Index < SymbolCount || !S->Renames.empty())
        StopAt(Index);
      return;
    }
    if (S->Renames.empty())
      return;
    const size_t Skip =
        Index > SymbolCount ? static_cast<size_t>(Index - SymbolCount) : 0;
    size_t Ordinal = 0;
    for (const auto &[Addr, Name] : S->Renames) {
      if (!dataRenameStandsAlone(*S, Addr))
        continue;
      if (Ordinal < Skip) {
        ++Ordinal;
        continue;
      }
      if (Emitted >= Limit || !Accept(Addr, Name, 0, false)) {
        StopAt(SymbolCount + Ordinal);
        return;
      }
      ++Ordinal;
    }
  });
  SymbolOS.flush();
  if (!S->LastError.empty())
    return nullptr;
  std::string Page = "{\"next\":";
  Page += Stopped ? std::to_string(Next) : "null";
  Page += ",\"symbols\":";
  Page += Symbols;
  Page += '}';
  return dupStr(Page);
}

const char *neverd_relocs_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr("[]");

  LinuxModuleRelocationSections Sections;
  if (S->Img.IsRelocatable && S->Img.isELF()) {
    auto Names = linuxModuleRelocationSections(S->Img);
    if (Names)
      Sections = std::move(*Names);
    else
      llvm::consumeError(Names.takeError());
  }
  llvm::json::Array Arr;
  for (const auto &Rel : S->Img.Relocations) {
    llvm::json::Object Obj;
    Obj["addr"] = vaHex(Rel.Address);
    Obj["type"] = static_cast<int64_t>(Rel.Type);
    Obj["symbol"] = jsonSafeText(Rel.SymbolName);
    Obj["section"] = jsonSafeText(Rel.SectionName);
    if (Rel.ELF && Rel.ELF->Source == ELFRelocationSource::SectionTable) {
      auto It = Sections.Targets.find(Rel.ELF->TableFileOffset);
      if (It != Sections.Targets.end()) {
        Obj["target_section"] = jsonSafeText(Sections.Names[It->second]);
        if (!Rel.HasExplicitAddend)
          if (auto A = Sections.implicitAddend(Rel.ELF->TableFileOffset,
                                               Rel.Type, Rel.ELF->RawOffset))
            Obj["implicit_addend"] = *A;
        // A local callback is often represented as an unnamed section
        // symbol plus an addend. Keep the value relative to that section.
        if (const auto &Sym = Rel.ELF->Symbol) {
          Obj["symbol_type"] = static_cast<int64_t>(Sym->Type);
          if (Sym->isDefined() &&
              Sym->SectionIndex < llvm::ELF::SHN_LORESERVE &&
              Sym->SectionIndex < Sections.Names.size()) {
            Obj["symbol_section"] =
                jsonSafeText(Sections.Names[Sym->SectionIndex]);
            Obj["symbol_value"] = vaHex(Sym->Value);
          }
        }
      }
    }
    Obj["addend"] = Rel.Addend;
    Obj["sym_index"] = static_cast<int64_t>(Rel.SymbolIndex);
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

namespace {
llvm::json::Object kernelConfiguration(const LinuxKernelConfig &Config,
                                       const BinaryImage &Image, bool Full) {
  const auto Gzip = llvm::ArrayRef<uint8_t>(Image.Raw).slice(Config.GzipOffset,
                                                             Config.GzipSize);
  llvm::json::Object Row;
  Row["gzip_offset"] = Config.GzipOffset;
  Row["gzip_size"] = Config.GzipSize;
  Row["gzip_sha256"] = llvm::toHex(neverd::sha256(Gzip), true);
  Row["size"] = Config.Text.size();
  Row["sha256"] = llvm::toHex(
      neverd::sha256(llvm::arrayRefFromStringRef(Config.Text)), true);
  Row["option_count"] = Config.Options.size();
  llvm::json::Object Options;
  if (Full) {
    for (const auto &Option : Config.Options)
      Options[Option.getKey().str()] = Option.getValue();
    Row["options"] = std::move(Options);
    Row["text"] = Config.Text;
    Row["gzip_hex"] = llvm::toHex(Gzip, true);
  } else {
    // Keep the ordinary headers report small. Missing names stay unknown.
    for (auto Name : {"CONFIG_64BIT",
                      "CONFIG_ARM64",
                      "CONFIG_X86_32",
                      "CONFIG_X86_64",
                      "CONFIG_X86_PAE",
                      "CONFIG_PAGE_OFFSET",
                      "CONFIG_X86_5LEVEL",
                      "CONFIG_ARM64_4K_PAGES",
                      "CONFIG_ARM64_16K_PAGES",
                      "CONFIG_ARM64_64K_PAGES",
                      "CONFIG_ARM64_VA_BITS",
                      "CONFIG_RELOCATABLE",
                      "CONFIG_RELR",
                      "CONFIG_IKCONFIG_PROC",
                      "CONFIG_PROC_FS",
                      "CONFIG_PROC_SYSCTL",
                      "CONFIG_SYSFS",
                      "CONFIG_OF",
                      "CONFIG_OF_FLATTREE",
                      "CONFIG_OF_KOBJ",
                      "CONFIG_KALLSYMS",
                      "CONFIG_KALLSYMS_ALL",
                      "CONFIG_DEBUG_INFO_BTF",
                      "CONFIG_DEBUG_INFO_BTF_MODULES",
                      "CONFIG_MODULES",
                      "CONFIG_MODULE_UNLOAD",
                      "CONFIG_MODVERSIONS",
                      "CONFIG_EXTENDED_MODVERSIONS",
                      "CONFIG_ANDROID_BINDER_IPC",
                      "CONFIG_RSEQ",
                      "CONFIG_DEBUG_RSEQ",
                      "CONFIG_RSEQ_SLICE_EXTENSION",
                      "CONFIG_RSEQ_DEBUG_DEFAULT_ENABLE",
                      "CONFIG_SCHED_MM_CID",
                      "CONFIG_SMP",
                      "CONFIG_NR_CPUS",
                      "CONFIG_PREEMPT",
                      "CONFIG_HZ"}) {
      auto I = Config.Options.find(Name);
      if (I != Config.Options.end())
        Options[Name] = I->getValue();
    }
    Row["features"] = std::move(Options);
  }
  return Row;
}

llvm::StringRef moduleBTFKind(const BinaryImage &Image) {
  if (Image.hasSection(".BTF.base"))
    return "distilled";
  auto Data = linuxModuleTypeBytes(Image);
  if (!Data) {
    llvm::consumeError(Data.takeError());
    return "invalid";
  }
  switch (types::moduleBTFKind(*Data)) {
  case types::BTFModuleKind::Standalone:
    return "standalone";
  case types::BTFModuleKind::Split:
    return "split";
  case types::BTFModuleKind::Invalid:
    return "invalid";
  }
  llvm_unreachable("unknown module BTF kind");
}
} // namespace

const char *neverd_linux_config_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  auto Config = readLinuxKernelConfig(S->Img);
  if (!Config) {
    S->setError(llvm::toString(Config.takeError()));
    return nullptr;
  }
  if (!*Config) {
    S->setError("no embedded Linux IKCONFIG in the loaded image");
    return nullptr;
  }
  return dupStr(jsonToString(kernelConfiguration(**Config, S->Img, true)));
}

const char *neverd_linux_modinfo_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  auto Records = linuxModuleRecords(S->Img);
  if (!Records) {
    S->setError(llvm::toString(Records.takeError()));
    return nullptr;
  }
  llvm::json::Array Rows;
  for (const auto &[Offset, Text] : *Records) {
    llvm::json::Object Row{{"file_offset", Offset}};
    auto [Key, Value] = Text.split('=');
    if (!Key.empty() && Value.data() && llvm::json::isUTF8(Text)) {
      Row["key"] = Key;
      Row["value"] = Value;
    } else {
      Row["raw_hex"] = llvm::toHex(Text, true);
    }
    Rows.push_back(std::move(Row));
  }
  return dupStr(jsonToString(llvm::json::Object{{"records", std::move(Rows)}}));
}

/// The linked BTF DATASEC gives variable offsets and sizes. Only an ELF
/// section or agreeing named exports establish its image address. Keep
/// ordinary exports usable when the optional debug information is absent.
static llvm::Expected<std::optional<llvm::json::Object>>
kernelPerCPU(const BinaryImage &Image,
             llvm::ArrayRef<LinuxKernelExport> Exports,
             const types::BTFDataSection &Section) {
  std::optional<va_t> Base;
  if (Image.isELF()) {
    for (const auto &S : Image.Sections) {
      if (S.Name != ".data..percpu")
        continue;
      if (Base || !S.isReadable() || !S.isWritable() || S.isExecutable() ||
          S.Size < Section.Size || S.FileSz < Section.Size)
        return llvm::createStringError("invalid ELF per-CPU section");
      Base = S.VA;
    }
    if (!Base)
      return std::nullopt;
  } else {
    // Local variables may share a name across compilation units. Exclude
    // those names and require two distinct offsets in a flat Image.
    llvm::StringMap<std::optional<uint32_t>> Offsets;
    for (const auto &V : Section.Variables) {
      auto [It, Added] = Offsets.try_emplace(V.Name, V.Offset);
      if (!Added)
        It->second.reset();
    }
    std::optional<uint32_t> First;
    bool Corroborated = false;
    for (const auto &E : Exports) {
      auto I = Offsets.find(E.Name);
      if (I == Offsets.end() || !I->second)
        continue;
      const auto Offset = *I->second;
      if (E.Address < Offset || (Base && *Base != E.Address - Offset))
        return llvm::createStringError("inconsistent per-CPU export addresses");
      Base = E.Address - Offset;
      if (!First)
        First = Offset;
      else if (*First != Offset)
        Corroborated = true;
    }
    if (!Corroborated)
      return std::nullopt;
  }
  if (!Base || *Base > InvalidVA - Section.Size ||
      !Image.readVA(*Base, Section.Size))
    return llvm::createStringError("unmapped per-CPU template");

  llvm::json::Array Variables;
  for (const auto &E : Exports) {
    if (E.Address < *Base || E.Address - *Base >= Section.Size)
      continue;
    const auto Offset = uint32_t(E.Address - *Base);
    auto It = llvm::lower_bound(
        Section.Variables, Offset,
        [](const auto &V, uint32_t O) { return V.Offset < O; });
    if (It == Section.Variables.end() || It->Offset != Offset)
      continue;
    llvm::json::Object Row{
        {"name", jsonSafeText(E.Name)}, {"offset", Offset}, {"size", It->Size}};
    if (It->Name != E.Name)
      Row["btf_name"] = jsonSafeText(It->Name);
    Variables.push_back(std::move(Row));
  }
  return llvm::json::Object{{"addr", vaHex(*Base)},
                            {"size", Section.Size},
                            {"variables", std::move(Variables)}};
}

static llvm::Error
kernelExportTypes(llvm::json::OStream &J, const BinaryImage &Image,
                  llvm::ArrayRef<LinuxKernelExport> Exports) {
  auto Bytes = linuxKernelTypeBytes(Image);
  if (!Bytes)
    return Bytes.takeError();
  if (Bytes->empty())
    return llvm::Error::success();
  auto Info = types::readBTFKernelInfo(*Bytes, !Image.isELF(),
                                       Image.Arch == Arch::X86 ? 4 : 8);
  if (!Info)
    return Info.takeError();
  if (Info->NextBitArgs && llvm::count_if(Exports, [](const auto &E) {
                             return E.Name == "_find_next_bit";
                           }) == 1)
    J.attributeObject("bitmap_abi", [&] {
      J.attribute("next_bit_args", *Info->NextBitArgs);
    });
  if (Info->PerCPU) {
    auto PC = kernelPerCPU(Image, Exports, *Info->PerCPU);
    if (!PC)
      return PC.takeError();
    if (*PC)
      J.attribute("per_cpu", std::move(**PC));
  }
  return llvm::Error::success();
}

static llvm::json::Object linuxExportJSON(const LinuxKernelExport &Entry) {
  llvm::json::Object Row{{"name", Entry.Name}, {"addr", vaHex(Entry.Address)}};
  if (Entry.Version)
    Row["crc"] = *Entry.Version;
  if (!Entry.Namespace.empty()) {
    if (llvm::json::isUTF8(Entry.Namespace))
      Row["namespace"] = Entry.Namespace;
    else
      Row["namespace_hex"] = llvm::toHex(Entry.Namespace, true);
  }
  return Row;
}

const char *neverd_linux_kernel_exports_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded || !isLinuxKernelTypeImage(S->Img)) {
    S->setError("expected a loaded Linux kernel image");
    return nullptr;
  }
  const auto Entries = linuxKernelExports(S->Img);
  if (Entries.empty()) {
    S->setError("no consistent Linux kernel export tables in the loaded image");
    return nullptr;
  }
  std::string Buffer;
  llvm::raw_string_ostream Stream(Buffer);
  llvm::json::OStream J(Stream);
  J.object([&] {
    J.attribute("arch", getArchName(S->Img.Arch));
    if (auto E = kernelExportTypes(J, S->Img, Entries))
      J.attribute("per_cpu_error", llvm::toString(std::move(E)));
    J.attributeArray("exports", [&] {
      for (const auto &Entry : Entries)
        J.value(linuxExportJSON(Entry));
    });
  });
  return dupStr(Buffer);
}

const char *neverd_linux_module_imports_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  auto Imports = linuxModuleImports(S->Img);
  if (!Imports) {
    S->setError(llvm::toString(Imports.takeError()));
    return nullptr;
  }
  auto Versions =
      linuxModuleVersions(S->Img, limits::loader::kMaxLinuxModuleInfoRecords);
  if (!Versions) {
    S->setError(llvm::toString(Versions.takeError()));
    return nullptr;
  }
  llvm::sort(*Versions);
  llvm::json::Array VersionsJSON;
  for (const auto &[Name, CRC] : *Versions)
    VersionsJSON.push_back(llvm::json::Object{{"name", Name}, {"crc", CRC}});
  llvm::json::Array Rows;
  uint64_t Total = 0;
  for (const auto &Item : *Imports) {
    const char *Kind = "other";
    switch (Item.Type) {
    case llvm::ELF::STT_NOTYPE:
      Kind = "unspecified";
      break;
    case llvm::ELF::STT_FUNC:
      Kind = "function";
      break;
    case llvm::ELF::STT_OBJECT:
      Kind = "object";
      break;
    }
    Total += Item.Branches + Item.Addresses + Item.Other;
    Rows.push_back(llvm::json::Object{
        {"name", Item.Name},
        {"binding", Item.Binding == llvm::ELF::STB_WEAK ? "weak" : "global"},
        {"kind", Kind},
        {"elf_type", Item.Type},
        {"branches", Item.Branches},
        {"addresses", Item.Addresses},
        {"other", Item.Other}});
  }
  llvm::json::Object Result{{"arch", getArchName(S->Img.Arch)},
                            {"relocations", Total},
                            {"versions", std::move(VersionsJSON)},
                            {"imports", std::move(Rows)}};
  const auto Exports = linuxModuleImageExports(S->Img);
  if (!Exports.empty()) {
    llvm::json::Array Entries;
    for (const auto &E : Exports)
      Entries.push_back(linuxExportJSON(E));
    Result["exports"] = std::move(Entries);
  }
  return dupStr(jsonToString(std::move(Result)));
}

const char *neverd_headers_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr("{}");
  // SBF function recovery includes optional Solana analysis. Header admission
  // must remain observable even when that later stage fails or is not run.
  if (S->Img.Arch != Arch::SBF)
    (void)S->synchronizeFunctions();

  llvm::json::Object Root;
  Root["entry"] = vaHex(S->Img.Entry);
  Root["base"] = vaHex(S->Img.Base);
  Root["arch"] =
      S->Processor ? S->LoadedChoice.Processor : getArchName(S->Img.Arch);
  Root["instruction_mode"] = getInstructionModeName(S->Img.Mode);
  Root["format"] = S->Processor ? "Plugin" : S->Img.getFormatName();
  if (S->Processor) {
    Root["processor_plugin"] = S->LoadedChoice.ProcessorPlugin;
    Root["processor_lift"] = S->Processor->Lift;
    Root["processor_graph_only"] = S->Processor->GraphOnly;
    if (!S->Processor->Reports.empty())
      Root["processor_reports"] = llvm::json::Object(S->Processor->Reports);
    Root["endian"] = S->Processor->BigEndian ? "BE" : "LE";
  }
  if (const auto Subsystem = S->Img.DynInfo.PESubsystem) {
    llvm::json::Object PE{{"subsystem", *Subsystem},
                          {"subsystem_source", "pe_optional_header"}};
    if (*Subsystem == llvm::COFF::IMAGE_SUBSYSTEM_WINDOWS_CUI)
      PE["subsystem_name"] = "windows_console";
    else if (*Subsystem == llvm::COFF::IMAGE_SUBSYSTEM_WINDOWS_GUI)
      PE["subsystem_name"] = "windows_gui";
    if (auto Table = coff_loader::readPETLSCallbackTable(S->Img)) {
      llvm::json::Array Entries;
      for (const auto &[Slot, Entry] : Table->Entries)
        Entries.emplace_back(
            llvm::json::Object{{"entry", vaHex(Entry)}, {"slot", vaHex(Slot)}});
      PE["tls_callback_table"] =
          llvm::json::Object{{"address", vaHex(Table->Address)},
                             {"complete", Table->Complete},
                             {"callbacks", std::move(Entries)}};
    }
    Root["pe"] = std::move(PE);
  }
  const ImageProfile Profile = identifyImageProfile(S->Img);
  llvm::json::Object Target;
  Target["system"] = imageSystemName(Profile.System);
  Target["domain"] = imageDomainName(Profile.Domain);
  Target["runtime"] = imageRuntimeName(Profile.Runtime);
  Target["conflicting_evidence"] = Profile.ConflictingEvidence;
  llvm::json::Array TargetEvidence, Years;
  for (llvm::StringRef Reason : Profile.Evidence)
    TargetEvidence.push_back(Reason);
  for (unsigned Year : Profile.VisualStudioYears)
    Years.push_back(Year);
  Target["evidence"] = std::move(TargetEvidence);
  Target["visual_studio_years"] = std::move(Years);
  Root["target_profile"] = std::move(Target);
  if (auto H = linuxArm64ImageHeader(S->Img)) {
    llvm::json::Object Row{{"text_offset", H->TextOffset},
                           {"image_size", H->ImageSize},
                           {"flags", H->Flags},
                           {"endianness", H->bigEndian() ? "big" : "little"},
                           {"near_dram_base", H->nearDRAMBase()}};
    if (H->PageSize)
      Row["page_size"] = *H->PageSize;
    Root["linux_arm64_image"] = std::move(Row);
  }
  if (auto Build = readLinuxKernelBuild(S->Img)) {
    llvm::json::Object Identity{
        {"machine", Build->Machine},
        {"sysname", "Linux"},
        {"uname", llvm::json::Object{{"nodename", Build->NodeName},
                                     {"release", Build->Release},
                                     {"version", Build->Version},
                                     {"domainname", Build->DomainName}}}};
    if (!Build->ProcVersion.empty())
      Identity["proc_version"] = Build->ProcVersion;
    if (!Build->AndroidBranch.empty()) {
      Identity["android_branch"] = Build->AndroidBranch;
      Identity["kmi_version"] = Build->KMIVersion;
    }
    Root["linux_identity"] = std::move(Identity);
  }
  if (auto Config = readLinuxKernelConfig(S->Img)) {
    if (*Config)
      Root["linux_config"] = kernelConfiguration(**Config, S->Img, false);
  } else {
    Root["linux_config"] =
        llvm::json::Object{{"error", llvm::toString(Config.takeError())}};
  }
  llvm::json::Object Kernel;
  if (const auto &Boot = S->Img.LinuxContainer) {
    Kernel = llvm::json::Object{
        {"compression", Boot->Compression},
        {"payload_offset", Boot->PayloadOffset},
        {"payload_size", Boot->PayloadSize},
        {Boot->IsModule ? "module_size" : "kernel_size", Boot->KernelSize},
        {Boot->IsModule ? "module_sha256" : "kernel_sha256",
         llvm::toHex(Boot->KernelSHA256, true)}};
    if (Boot->AndroidHeaderVersion)
      Kernel["android_header_version"] = *Boot->AndroidHeaderVersion;
    if (Boot->X86Protocol)
      Kernel["x86_boot_protocol"] = *Boot->X86Protocol;
    if (Boot->UnifiedKernelImage)
      Kernel["unified_kernel_image"] = true;
    if (Boot->InitrdSize) {
      Kernel["initrd_offset"] = Boot->InitrdOffset;
      Kernel["initrd_size"] = Boot->InitrdSize;
      Kernel["input_sha256"] = inputSha256(*S);
    }
    if (Boot->EFIZboot)
      Kernel["efi_zboot"] = true;
  }
  if (auto M = linuxModuleInfo(S->Img)) {
    Kernel["vermagic"] = jsonSafeText(M->VersionMagic);
    if (S->Img.hasSection(".BTF"))
      Kernel["btf_kind"] = moduleBTFKind(S->Img);
    if (!M->Name.empty())
      Kernel["name"] = jsonSafeText(M->Name);
    if (!M->Description.empty())
      Kernel["description"] = jsonSafeText(M->Description);
    if (!M->SourceVersion.empty())
      Kernel["srcversion"] = jsonSafeText(M->SourceVersion);
    Kernel["alias_count"] = M->AliasCount;
    Kernel["firmware_count"] = M->FirmwareCount;
    if (M->Dependencies) {
      llvm::json::Array Dependencies;
      auto Names = *M->Dependencies;
      while (!Names.empty()) {
        auto [First, Rest] = Names.split(',');
        if (!First.empty())
          Dependencies.push_back(jsonSafeText(First));
        Names = Rest;
      }
      Kernel["depends"] = std::move(Dependencies);
    }
  }
  if (!Kernel.empty())
    Root[S->Img.IsRelocatable ? "linux_module" : "linux_boot"] =
        std::move(Kernel);
  if (const auto &Selection = S->SigDB.automaticSelection()) {
    llvm::json::Object Statistics;
    Statistics["available_files"] = int64_t(Selection->AvailableFiles);
    Statistics["selected_files"] = int64_t(Selection->SelectedFiles);
    Statistics["skipped_files"] =
        int64_t(Selection->AvailableFiles - Selection->SelectedFiles);
    Root["signature_selection"] = std::move(Statistics);
  }
  Root["bits"] = S->Processor ? 0 : S->Img.is64Bit() ? 64 : 32;
  Root["file_path"] = jsonSafeText(pathToUTF8(S->FilePath));
  if (S->Img.MachOSharedCache) {
    using namespace macho_loader::cache_load;
    auto Cache = sharedCacheIdentity(S->Img);
    Cache[kAuthCountKey] = int64_t(S->Img.MachOAuthenticatedPointers.size());
    Cache[kResolvedCountKey] =
        int64_t(S->Img.MachOResolvedChainedPointerSlots.size());
    Cache[kSymbolCountKey] =
        int64_t(S->Img.MachOSharedCacheSymbolPointers.size());
    Root[kCacheKey] = std::move(Cache);
  }

  Root["file_size"] = static_cast<int64_t>(S->inputFileSize());

  Root["segment_count"] = static_cast<int64_t>(S->Img.Segments.size());
  Root["section_count"] = static_cast<int64_t>(S->Img.Sections.size());
  Root["func_count"] = static_cast<int64_t>(S->Functions.size());
  if (S->Img.Arch == Arch::SBF)
    Root["func_count_status"] =
        S->SBFFunctionsSynchronized ? "recovered" : "image_inventory";
  Root["symbol_count"] = static_cast<int64_t>(S->Img.Symbols.size());
  Root["import_count"] = static_cast<int64_t>(S->Img.Imports.size());
  Root["export_count"] = inspectionExportCount(S->Img);
  Root["reloc_count"] = static_cast<int64_t>(S->Img.Relocations.size());
  Root["base_reloc_count"] =
      static_cast<int64_t>(S->Img.BaseRelocations.size());

  if (S->Img.SBF) {
    const sbf::Metadata &Metadata = *S->Img.SBF;
    llvm::json::Object SBF;
    SBF["version"] = sbf::versionName(Metadata.Version);
    SBF["version_display"] = sbf::versionDisplayName(Metadata.Version);
    SBF["elf_flags"] = static_cast<int64_t>(Metadata.ELFFlags);
    SBF["machine"] = static_cast<int64_t>(Metadata.Machine);
    llvm::StringRef MachineName = sbf::kUnknownELFMachineName;
    if (Metadata.Machine == sbf::kELFMachineBPF)
      MachineName = sbf::kELFMachineBPFName;
    else if (Metadata.Machine == sbf::kELFMachineSBPF)
      MachineName = sbf::kELFMachineSBPFName;
    SBF["machine_name"] = MachineName;
    SBF["layout"] =
        Metadata.StrictLayout ? sbf::kStrictLayoutName : sbf::kLegacyLayoutName;
    SBF["debug_enrichment"] =
        sbf::debugEnrichmentStatusName(Metadata.DebugEnrichment);
    llvm::json::Object Text;
    Text["file_offset"] = static_cast<int64_t>(Metadata.TextFile.Offset);
    Text["file_size"] = static_cast<int64_t>(Metadata.TextFile.Size);
    Text["vm_address"] = vaHex(Metadata.TextVM.Address);
    Text["vm_size"] = static_cast<int64_t>(Metadata.TextVM.Size);
    SBF["text"] = std::move(Text);
    llvm::json::Object Rodata;
    Rodata["file_offset"] = static_cast<int64_t>(Metadata.RodataFile.Offset);
    Rodata["file_size"] = static_cast<int64_t>(Metadata.RodataFile.Size);
    Rodata["vm_address"] = vaHex(Metadata.RodataVM.Address);
    Rodata["vm_size"] = static_cast<int64_t>(Metadata.RodataVM.Size);
    SBF["rodata"] = std::move(Rodata);
    Root["sbf"] = std::move(SBF);
  }

  if (S->Img.EVM)
    Root["evm"] = describeEVMImage(*S->Img.EVM);

  // The language whose runtime built the image, which decides how its names
  // read.  Evidence comes from LanguageRuntime.def, the version from the
  // image's own release string.
  const LanguageRuntimeInfo &Language = S->Img.ExceptionMetadata.Runtime;
  llvm::json::Object LanguageInfo;
  LanguageInfo["runtime"] = getSourceLanguageRuntimeName(Language.Runtime);
  if (!Language.Version.empty())
    LanguageInfo["version"] = jsonSafeText(Language.Version);
  llvm::json::Array Secondary;
  for (SourceLanguageRuntime Runtime : Language.SecondaryRuntimes)
    Secondary.push_back(getSourceLanguageRuntimeName(Runtime));
  LanguageInfo["secondary"] = std::move(Secondary);
  llvm::json::Array Evidence;
  for (const std::string &Item : Language.Evidence)
    Evidence.push_back(jsonSafeText(Item));
  LanguageInfo["evidence"] = std::move(Evidence);
  // The languages its pseudocode reads in: C, and the program's own.
  llvm::json::Array Pseudocode;
  for (SourceDialect Dialect : offeredSourceDialects(Language))
    Pseudocode.push_back(sourceDialectKey(Dialect));
  LanguageInfo["pseudocode"] = std::move(Pseudocode);
  Root["language"] = std::move(LanguageInfo);

  llvm::json::Object Dyn;
  const auto &DI = S->Img.DynInfo;
  if (!DI.SOName.empty())
    Dyn["soname"] = DI.SOName;
  if (!DI.NeededLibs.empty()) {
    llvm::json::Array Needed;
    for (const auto &Lib : DI.NeededLibs)
      Needed.push_back(Lib);
    Dyn["needed"] = std::move(Needed);
  }
  if (!DI.RPaths.empty()) {
    llvm::json::Array RP;
    for (const auto &P : DI.RPaths)
      RP.push_back(P);
    Dyn["rpaths"] = std::move(RP);
  }
  if (DI.InitAddr)
    Dyn["init_addr"] = vaHex(DI.InitAddr);
  if (DI.FiniAddr)
    Dyn["fini_addr"] = vaHex(DI.FiniAddr);
  if (!DI.PreinitArray.empty()) {
    llvm::json::Array PA;
    for (auto A : DI.PreinitArray)
      PA.push_back(vaHex(A));
    Dyn["preinit_array"] = std::move(PA);
  }
  if (!DI.InitArray.empty()) {
    llvm::json::Array IA;
    for (auto A : DI.InitArray)
      IA.push_back(vaHex(A));
    Dyn["init_array"] = std::move(IA);
  }
  if (!DI.FiniArray.empty()) {
    llvm::json::Array FA;
    for (auto A : DI.FiniArray)
      FA.push_back(vaHex(A));
    Dyn["fini_array"] = std::move(FA);
  }
  if (!DI.PDBPath.empty())
    Dyn["pdb_path"] = DI.PDBPath;
  if (const auto Request = pdbSymbolRequest(S->Img))
    Dyn["pdb_symbol"] =
        llvm::json::Object{{"file", Request->FileName}, {"key", Request->Key}};
  Root["debug_info"] =
      llvm::json::Object{{"enabled", S->DbgRequest.Enabled},
                         {"kind", debugInfoKindName(S->DbgKind)},
                         {"path", pathToUTF8(S->DbgPath)},
                         {"files", debugInfoFilesJson(*S)}};
  if (!DI.UUID.empty())
    Dyn["uuid"] = DI.UUID;
  if (!DI.MinOSVersion.empty())
    Dyn["min_os_version"] = DI.MinOSVersion;
  if (DI.SecurityCookieRVA)
    Dyn["security_cookie_rva"] = vaHex(DI.SecurityCookieRVA);
  if (DI.GuardCFCheckFunctionRVA)
    Dyn["guard_cf_check_rva"] = vaHex(DI.GuardCFCheckFunctionRVA);
  Root["dynamic"] = std::move(Dyn);

  return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
}

const char *neverd_entrypoints_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded) {
    if (S)
      S->setError("session not loaded");
    return dupStr("[]");
  }
  const auto &Img = S->Img;
  const auto &DI = Img.DynInfo;

  llvm::SmallVector<std::pair<const char *, va_t>> Entries;
  std::set<va_t> Addrs;
  const auto AddEntry = [&](const char *Type, va_t Addr,
                            bool AllowZero = false) {
    if (!Addr && !AllowZero)
      return;
    Entries.emplace_back(Type, Addr);
    Addrs.insert(Addr);
  };

  AddEntry("entry", Img.Entry, hasMainEntryPoint(Img));
  AddEntry("init", DI.InitAddr);
  AddEntry("fini", DI.FiniAddr);
  for (va_t Addr : DI.PreinitArray)
    AddEntry("preinit_array", Addr);
  for (va_t Addr : DI.InitArray)
    AddEntry("init_array", Addr);
  for (va_t Addr : DI.FiniArray)
    AddEntry("fini_array", Addr);
  if (Entries.empty())
    return dupStr("[]");

  // Resolve names together, while retaining entry kinds, order and repeats.
  const auto Names = functionNamesAt(Img, Addrs);
  llvm::json::Array Arr;
  for (const auto &[Type, Addr] : Entries) {
    llvm::json::Object O;
    O["type"] = Type;
    O["addr"] = vaHex(Addr);
    O["name"] = jsonSafeText(Names.at(Addr));
    if (Addr == Img.Entry && Img.Format == BinaryFormat::COFF &&
        (Img.DynInfo.PECharacteristics & llvm::COFF::IMAGE_FILE_DLL))
      O["suggested_name"] = "DllEntryPoint";
    Arr.push_back(std::move(O));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

namespace {
struct MetadataPage {
  int Count = 0;
  va_t NextAddress = 0;
};

/// One owning record/field projection for native and JSON consumers.
template <typename Visitor>
MetadataPage visitMetadataItems(const Session &S, va_t FirstAddress,
                                int MaxItems, Visitor &&Visit) {
  const auto Records = coff_loader::x64RuntimeFunctionRecords(S.Img);
  const size_t Limit = std::clamp(MaxItems, 1, kMaxDataSlotsPerQuery);
  auto At = std::lower_bound(Records.begin(), Records.end(), FirstAddress,
                             [&](const auto &Row, va_t Address) {
                               return S.Img.Base + Row.RecordRVA < Address;
                             });
  MetadataPage Page;
  while (At != Records.end() && size_t(Page.Count) < Limit) {
    const neverd_metadata_field_v1 Fields[] = {
        {sizeof(neverd_metadata_field_v1), 0, 4, S.Img.Base + At->BeginRVA,
         "BeginAddress", "range_begin"},
        {sizeof(neverd_metadata_field_v1), 4, 4, S.Img.Base + At->EndRVA,
         "EndAddress", "range_end"},
        {sizeof(neverd_metadata_field_v1), 8, 4, S.Img.Base + At->UnwindInfoRVA,
         "UnwindInfoAddress", "unwind_info"}};
    const neverd_metadata_item_v1 Item{sizeof(neverd_metadata_item_v1),
                                       S.Img.Base + At->RecordRVA,
                                       12,
                                       "RUNTIME_FUNCTION",
                                       Fields,
                                       std::size(Fields)};
    ++At;
    ++Page.Count;
    if (!Visit(Item))
      break;
  }
  if (At != Records.end())
    Page.NextAddress = S.Img.Base + At->RecordRVA;
  return Page;
}
} // namespace

int neverd_visit_metadata_items(neverd_session_t Sess, neverd_va_t FirstAddress,
                                int MaxItems,
                                neverd_metadata_visitor_fn Visitor,
                                void *UserData, neverd_va_t *NextAddress) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded || !Visitor || !NextAddress) {
    S->setError(!S->Loaded ? "no binary loaded"
                           : "metadata visitor and cursor are required");
    return -1;
  }
  try {
    const auto Page =
        visitMetadataItems(*S, FirstAddress, MaxItems, [&](const auto &Item) {
          return Visitor(UserData, &Item);
        });
    *NextAddress = Page.NextAddress;
    return Page.Count;
  } catch (const std::exception &E) {
    S->setError(E.what());
    return -1;
  }
}

const char *neverd_metadata_items_json(neverd_session_t Sess,
                                       neverd_va_t FirstAddress, int MaxItems) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::json::OStream J(OS);
  J.object([&] {
    MetadataPage Page;
    J.attributeArray("items", [&] {
      Page =
          visitMetadataItems(*S, FirstAddress, MaxItems, [&](const auto &Item) {
            J.object([&] {
              J.attribute("address", vaHex(Item.address));
              J.attributeArray("fields", [&] {
                for (const auto &Field :
                     llvm::ArrayRef(Item.fields, Item.field_count))
                  J.object([&] {
                    J.attribute("name", Field.name);
                    J.attribute("offset", Field.offset);
                    J.attribute("role", Field.role);
                    J.attribute("size", Field.size);
                    J.attribute("target", vaHex(Field.target));
                  });
              });
              J.attribute("size", Item.size);
              J.attribute("type", Item.type);
            });
            return true;
          });
    });
    J.attribute("next_address",
                !Page.NextAddress ? llvm::json::Value(nullptr)
                                  : llvm::json::Value(vaHex(Page.NextAddress)));
  });
  return dupStr(Text);
}

const char *neverd_function_presentation_json(neverd_session_t Sess,
                                              neverd_va_t Entry) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  const auto Function = std::lower_bound(
      S->Functions.begin(), S->Functions.end(), Entry,
      [](const auto &F, va_t Address) { return F.Entry < Address; });
  if (Function == S->Functions.end() || Function->Entry != Entry) {
    S->setError("no function starts at " + vaHex(Entry));
    return nullptr;
  }
  llvm::json::Object Row{{"entry", vaHex(Entry)}, {"thunk", false}};
  const auto &Img = S->Img;
  if (Entry == Img.Entry && Img.Format == BinaryFormat::COFF &&
      (Img.DynInfo.PECharacteristics & llvm::COFF::IMAGE_FILE_DLL))
    Row["suggested_name"] = "DllEntryPoint";
  // Inspect only an unconditional transfer, not an adjusted-argument wrapper.
  // No target is made into a function by this presentation query. A plugin,
  // EVM or SBF function has no native instruction to decode.
  InstructionFlowScratch Scratch;
  if (!S->Processor && Img.Arch != Arch::EVM && Img.Arch != Arch::SBF)
    decodeNativeRange(
        Img, S->Dec, Entry, 0, 1, [&](const auto &I, const auto *, int) {
          const auto Flow = Scratch.summarize(Img, S->Dec, I);
          const auto Target = std::lower_bound(
              S->Functions.begin(), S->Functions.end(), Flow.Target,
              [](const auto &Function, va_t Address) {
                return Function.Entry < Address;
              });
          const bool ListedTarget =
              Target != S->Functions.end() && Target->Entry == Flow.Target;
          const bool OutsideRange =
              Function->Size >= I.Size &&
              (Flow.Target < Entry || Flow.Target - Entry >= Function->Size);
          if (Flow.Kind == "jump" && Flow.Target != InvalidVA &&
              Flow.Target != Entry && (ListedTarget || OutsideRange) &&
              Img.isFunctionEntryCandidateAt(Flow.Target)) {
            Row["thunk"] = true;
            Row["thunk_target"] = vaHex(Flow.Target);
          }
          return false;
        });
  if (const auto User = S->FunctionAttributeEdits.find(Entry);
      User != S->FunctionAttributeEdits.end() && User->second.Type) {
    Row["prototype"] = *User->second.Type;
  } else if (!S->Processor) {
    // A nameless DLL routine has no catalog prototype to resolve. The
    // platform entry text is already owned here; showing it does not require
    // importing all compiler headers. Explicit type inputs retain the full
    // resolution route and its existing precedence.
    const auto EntryDeclaration = S->platformEntryDeclaration();
    const bool PlatformOnly =
        !EntryDeclaration.empty() && !S->Dbg && !S->LocalTypes &&
        S->TypeDeclarations.empty() && S->TypeLibraryChoice.Added.empty() &&
        S->TypeLibraryChoice.Removed.empty() && S->SigDB.matches().empty() &&
        Function->LinkageOrigin < NameOrigin::Stated;
    if (PlatformOnly) {
      if (Entry == Img.Entry) {
        Row["prototype"] = EntryDeclaration;
        Row["prototype_name"] = "DllEntryPoint";
      }
    } else if (const auto Prototype = entryPrototype(*S, Entry)) {
      Row["prototype"] = Prototype->PrototypeDeclaration;
      Row["prototype_name"] = Prototype->Name;
      if (Entry == Img.Entry && !S->LocalTypeEntryDeclaration.empty())
        Row["prototype_name"] = "DllEntryPoint";
    }
  }
  S->clearError();
  return dupStr(jsonToString(std::move(Row)));
}

const char *neverd_project_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->Loaded || S->MemoryInputBytes) {
    S->setError("no file is loaded");
    return nullptr;
  }
  llvm::json::Object Input = projectInput(*S);
  std::optional<llvm::json::Object> Recorded = recordedInput(*S);
  const bool Matches = !Recorded || matchesProjectInput(*Recorded, Input);
  return dupStr(jsonToString(llvm::json::Object{
      {"folder",
       jsonSafeText(pathToUTF8(project_files::folder(S->projectInputPath())))},
      {"input", std::move(Input)},
      {"recorded", Recorded ? llvm::json::Value(std::move(*Recorded))
                            : llvm::json::Value(nullptr)},
      {"matches", Matches}}));
}

int neverd_project_record(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->Loaded || !S->requireFileBacked())
    return -1;
  return recordProjectInput(S) ? 0 : -1;
}

const char *neverd_session_input_sha256(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return dupStr(S->Loaded ? inputSha256(*S) : std::string());
}

const char *neverd_sha256_hex(const unsigned char *Data, size_t Size) {
  if (!Data && Size)
    return nullptr;
  return dupStr(llvm::toHex(neverd::sha256({Data, Size}), true));
}

const char *neverd_dashboard_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return dupStr("{}");
  (void)S->synchronizeFunctions();

  llvm::json::Object Root;

  llvm::json::Object File;
  File["path"] = jsonSafeText(pathToUTF8(S->FilePath));
  File["name"] = jsonSafeText(pathToUTF8(S->FilePath.filename()));
  File["format"] = S->Processor ? "Plugin" : S->Img.getFormatName();
  File["arch"] =
      S->Processor ? S->LoadedChoice.Processor : getArchName(S->Img.Arch);
  File["instruction_mode"] = getInstructionModeName(S->Img.Mode);
  File["bits"] = S->Processor ? 0 : S->Img.is64Bit() ? 64 : 32;
  File["entry"] = vaHex(S->Img.Entry);
  File["base"] = vaHex(S->Img.Base);
  File["endian"] = S->Processor && S->Processor->BigEndian ? "BE" : "LE";
  File["size"] = static_cast<int64_t>(S->inputFileSize());
  Root["file"] = std::move(File);

  llvm::json::Object Hashes;
  std::ifstream Ifs;
  if (S->MemoryInputBytes) {
    if (S->Img.InputFileSHA256)
      Hashes["sha256"] = llvm::toHex(*S->Img.InputFileSHA256, true);
  } else {
    Ifs.open(S->FilePath, std::ios::binary);
  }
  if (Ifs.is_open()) {
    llvm::MD5 Md5;
    uint32_t Crc = 0;
    char Buf[8192];
    while (Ifs.read(Buf, sizeof(Buf)) || Ifs.gcount() > 0) {
      auto Count = static_cast<size_t>(Ifs.gcount());
      const llvm::ArrayRef<uint8_t> Chunk(
          reinterpret_cast<const uint8_t *>(Buf), Count);
      Md5.update(Chunk);
      Crc = llvm::crc32(Crc, Chunk);
    }
    llvm::MD5::MD5Result Md5Res;
    Md5.final(Md5Res);
    Hashes["md5"] = Md5Res.digest().str().lower();
    Hashes["sha256"] = inputSha256(*S);
    Hashes["crc32"] = llvm::utohexstr(Crc, /*LowerCase=*/true, /*Width=*/8);
  }
  Root["hashes"] = std::move(Hashes);

  llvm::json::Object Counts;
  Counts["functions"] = static_cast<int64_t>(S->Functions.size());
  Counts["imports"] = static_cast<int64_t>(S->Img.Imports.size());
  Counts["exports"] = inspectionExportCount(S->Img);
  int64_t StringCount = 0;
  for (const auto &Seg : S->Img.Segments) {
    if (Seg.isExecutable())
      continue;
    const uint8_t *Data = Seg.Data.data();
    size_t Len = Seg.Data.size();
    size_t RunLen = 0;
    for (size_t I = 0; I <= Len; ++I) {
      uint8_t B = (I < Len) ? Data[I] : 0;
      bool IsPrintable = (B >= 0x20 && B < 0x7F) || B == '\t' || B == '\n';
      if (IsPrintable) {
        ++RunLen;
      } else {
        if (RunLen >= 4 && B == 0)
          ++StringCount;
        RunLen = 0;
      }
    }
  }
  Counts["strings"] = StringCount;
  Counts["symbols"] = static_cast<int64_t>(S->Img.Symbols.size());
  Counts["segments"] = static_cast<int64_t>(S->Img.Segments.size());
  Counts["sections"] = static_cast<int64_t>(S->Img.Sections.size());
  Counts["relocations"] = static_cast<int64_t>(S->Img.Relocations.size());
  Counts["entrypoints"] = static_cast<int64_t>(
      (hasMainEntryPoint(S->Img) ? 1 : 0) + S->Img.DynInfo.PreinitArray.size() +
      S->Img.DynInfo.InitArray.size() + S->Img.DynInfo.FiniArray.size() +
      (S->Img.DynInfo.InitAddr ? 1 : 0) + (S->Img.DynInfo.FiniAddr ? 1 : 0));
  Root["counts"] = std::move(Counts);

  llvm::json::Array Libs;
  for (const auto &Lib : S->Img.DynInfo.NeededLibs)
    Libs.push_back(Lib);
  Root["libraries"] = std::move(Libs);

  return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
}

// ===--------------------------------------------------------------------===//
// Address resolution
// ===--------------------------------------------------------------------===//

const char *neverd_resolve_addr(neverd_session_t Sess, neverd_va_t Addr) {
  auto *S = toSession(Sess);
  if (!S->Loaded)
    return nullptr;
  (void)S->synchronizeFunctions();

  llvm::json::Object Obj;

  Obj = S->functionIdentity(Addr);
  if (!Obj.empty()) {
    Obj["type"] = "function";
    return dupStr(jsonToString(llvm::json::Value(std::move(Obj))));
  }

  if (const Import *Imp = S->Img.findImportAt(Addr)) {
    Obj["type"] = "import";
    Obj["name"] = jsonSafeText(Imp->Name);
    Obj["module"] = jsonSafeText(Imp->Module);
    Obj["addr"] = vaHex(Addr);
    return dupStr(jsonToString(llvm::json::Value(std::move(Obj))));
  }

  std::vector<Export> Storage;
  for (const auto &Exp : inspectionExports(S->Img, Storage, Addr)) {
    if (Exp.Addr == Addr) {
      Obj["type"] = "export";
      Obj["name"] = jsonSafeText(Exp.Name);
      Obj["addr"] = vaHex(Addr);
      return dupStr(jsonToString(llvm::json::Value(std::move(Obj))));
    }
  }

  for (const auto &Seg : S->Img.Segments) {
    if (!Seg.contains(Addr))
      continue;
    if (Seg.isExecutable())
      continue;
    uint64_t Off64 = Addr - Seg.VA;
    if (Off64 < Seg.Data.size()) {
      size_t Off = static_cast<size_t>(Off64);
      const uint8_t *P = Seg.Data.data() + Off;
      size_t Remain = Seg.Data.size() - Off;
      size_t Len = 0;
      while (Len < Remain &&
             Len < ::neverd::sdk::kNeverDCAPIInfoNeverdResolveAddrLenLimit &&
             P[Len] >= 0x20 && P[Len] < 0x7f)
        ++Len;
      if (Len >= 4 && (Len >= Remain || P[Len] == 0)) {
        Obj["type"] = "string";
        Obj["value"] = std::string(reinterpret_cast<const char *>(P), Len);
        Obj["addr"] = vaHex(Addr);
        return dupStr(jsonToString(llvm::json::Value(std::move(Obj))));
      }
    }
  }

  return nullptr;
}

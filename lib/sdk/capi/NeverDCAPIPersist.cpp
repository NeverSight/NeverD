//===- NeverDCAPIPersist.cpp - C API: annotations and renames -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Per-address annotations and persistent function renaming.
///
//===----------------------------------------------------------------------===//

#include "BytecodeOperands.h"
#include "JSONText.h"
#include "LoadOptions.h"
#include "SessionImpl.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/NativeOperands.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/InternalNoReturn.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/ir/low/PlatformEvidence.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/Archive/StaticLibrary.h"
#include "neverd/loader/COFF/HybridView.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/loader/MachO/UniversalSliceLoad.h"
#include "neverd/loader/Raw/ISAIdentify.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/sdk/Limits.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/ProjectFiles.h"
#include "neverd/support/ProjectWriteLock.h"
#include "neverd/support/StringScan.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

/// Read the text-mode filebuf directly, like istreambuf_iterator, but transfer
/// whole blocks instead of appending one character at a time. No seek or
/// file-size assumption: short reads, text translation and EOF remain the
/// filebuf's responsibility.
static std::string readSidecarText(std::ifstream &In) {
  constexpr size_t ChunkBytes = limits::support::kProjectStreamBytes;
  // SDK clients can call us on threads with small stacks. Keep the bounded
  // scratch space off the caller's stack and avoid initializing unused bytes.
  auto Buffer = std::make_unique_for_overwrite<char[]>(ChunkBytes);
  std::string Content;
  auto *Source = In.rdbuf();
  while (const auto Count = Source->sgetn(Buffer.get(), ChunkBytes))
    Content.append(Buffer.get(), static_cast<size_t>(Count));
  return Content;
}

// ===--------------------------------------------------------------------===//
// Annotations
// ===--------------------------------------------------------------------===//

static std::filesystem::path annotationPath(const Session *S) {
  return project_files::path(S->projectInputPath(),
                             project_files::File::Annotations);
}

static std::optional<va_t>
parsePersistedAddress(const llvm::json::Value &Value) {
  if (auto Str = Value.getAsString()) {
    llvm::StringRef Ref(*Str);
    if (Ref.empty() || Ref.front() == '-')
      return std::nullopt;
    if (Ref.consume_front("0x") || Ref.consume_front("0X")) {
      if (Ref.empty())
        return std::nullopt;
    }
    va_t Addr = 0;
    if (Ref.getAsInteger(16, Addr))
      return std::nullopt;
    return Addr;
  }

  if (auto Integer = Value.getAsUINT64())
    return *Integer;

  if (auto Num = Value.getAsNumber()) {
    if (!std::isfinite(*Num) || *Num < 0.0 || *Num >= 18446744073709551616.0 ||
        std::trunc(*Num) != *Num)
      return std::nullopt;
    return static_cast<va_t>(*Num);
  }
  return std::nullopt;
}

void neverd_annotation_set(neverd_session_t Sess, neverd_va_t Addr,
                           const char *Text) {
  auto *S = toSession(Sess);
  if (Text && Text[0])
    S->Annotations[Addr] = Text;
  else
    S->Annotations.erase(Addr);
}

void neverd_annotation_remove(neverd_session_t Sess, neverd_va_t Addr) {
  toSession(Sess)->Annotations.erase(Addr);
}

const char *neverd_annotation_get(neverd_session_t Sess, neverd_va_t Addr) {
  auto *S = toSession(Sess);
  auto It = S->Annotations.find(Addr);
  if (It == S->Annotations.end())
    return nullptr;
  return dupStr(It->second);
}

const char *neverd_annotations_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  llvm::json::Array Arr;
  for (const auto &[Addr, Text] : S->Annotations) {
    llvm::json::Object Obj;
    Obj["addr"] = vaHex(Addr);
    Obj["text"] = Text;
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

int neverd_annotations_save(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->requireFileBacked())
    return 1;
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return 1;
  }
  ProjectWriteLock Lock(S->FilePath, S->projectNamespaceSuffix());
  if (!Lock) {
    S->setError("project writer unavailable: " + Lock.error());
    return 1;
  }
  llvm::json::Array Arr;
  for (const auto &[Addr, Text] : S->Annotations) {
    llvm::json::Object Obj;
    // Store the address as a hex string, mirroring neverd_annotations_json,
    // to preserve full address precision across JSON consumers.
    Obj["addr"] = vaHex(Addr);
    Obj["text"] = Text;
    Arr.push_back(std::move(Obj));
  }
  return saveSidecar(S, annotationPath(S), std::move(Arr), "annotations") ? 0
                                                                          : 1;
}

int neverd_annotations_load(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->requireFileBacked())
    return 1;
  if (!S->Loaded)
    return 1;
  auto Path = annotationPath(S);
  std::error_code EC;
  const bool Exists = std::filesystem::exists(Path, EC);
  if (EC) {
    S->setError("cannot inspect annotations: " + EC.message());
    return 1;
  }
  if (!Exists) {
    S->Annotations.clear();
    return 0;
  }
  std::ifstream In(Path);
  if (!In.is_open()) {
    S->setError("cannot read annotations");
    return 1;
  }
  std::string Content = readSidecarText(In);
  auto Parsed = llvm::json::parse(Content);
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    S->setError("annotations sidecar is not valid JSON");
    return 1;
  }
  auto *Arr = Parsed->getAsArray();
  if (!Arr)
    return 1;
  std::map<va_t, std::string> Annotations;
  for (const auto &Item : *Arr) {
    auto *Obj = Item.getAsObject();
    const auto *AddrVal = Obj ? Obj->get("addr") : nullptr;
    const auto Text = Obj ? Obj->getString("text") : std::nullopt;
    const auto Addr = AddrVal ? parsePersistedAddress(*AddrVal) : std::nullopt;
    if (!Addr || !Text || !Annotations.emplace(*Addr, Text->str()).second) {
      S->setError("annotations sidecar has an invalid or duplicate row");
      return 1;
    }
  }
  S->Annotations = std::move(Annotations);
  return 0;
}

// ===--------------------------------------------------------------------===//
// Symbol renaming
// ===--------------------------------------------------------------------===//

namespace {
/// The address an automatic name such as `loc_F2329` or `qword_3FB8` reads
/// as (neverd/AutomaticNames.def, neverd/DataNames.def), else nothing.
std::optional<va_t> automaticNameAddress(llvm::StringRef Name) {
  static constexpr llvm::StringLiteral Prefixes[] = {
#define NEVERD_AUTOMATIC_NAME_PREFIX(Prefix) Prefix,
#include "neverd/AutomaticNames.def"
#define NEVERD_DATA_SIZE_NAME(SizeKeyword, Bytes, Prefix) Prefix,
#define NEVERD_DATA_ITEM_NAME(Id, Prefix) Prefix,
#include "neverd/DataNames.def"
  };
  constexpr size_t MaxHexDigits = 16;
  for (llvm::StringRef Prefix : Prefixes) {
    llvm::StringRef Digits = Name;
    va_t Address = 0;
    if (Digits.consume_front(Prefix) && !Digits.empty() &&
        Digits.size() <= MaxHexDigits && !Digits.getAsInteger(16, Address))
      return Address;
  }
  return std::nullopt;
}

/// Why \p Name cannot name \p Addr, as neverd_name_check answers; nothing
/// when it can.  The function list must be synchronized.
std::optional<std::string> nameProblem(const Session &S, va_t Addr,
                                       llvm::StringRef Name) {
  if (Name.size() > kMaxUserNameBytes ||
      llvm::any_of(Name, [](unsigned char C) { return C <= ' ' || C == 0x7f; }))
    return std::string("a name has at most 4096 bytes and no spaces or "
                       "control characters");
  if (Name.empty())
    return std::nullopt;
  if (automaticNameAddress(Name))
    return Name.str() + " is an automatic name; choose another";
  // A name leads to one address: a function's, the user's, or a symbol's no
  // user name replaces.  An import's name, which the image gives the import's
  // stub and slot, a local copy may take, as a PDB or a map file names one.
  const auto usedAt = [&](va_t Other) {
    return "the name " + Name.str() + " is used at " + vaHex(Other);
  };
  const auto importing = [&](va_t At) {
    return At == 0 || S.Img.findImportAt(At) != nullptr;
  };
  // A name no listed function has, where the index of their names reads the
  // list as it is, leads to none of them.
  const bool Indexed = S.NameIndex &&
                       S.NameIndex->Revision == S.FunctionListRevision &&
                       S.NameIndex->List == S.Functions.data() &&
                       S.NameIndex->Count == S.Functions.size();
  if (!Indexed || S.NameIndex->FirstNamed.contains(Name.str()))
    for (const FuncInfo &F : S.Functions)
      if (F.Entry != Addr && F.Name == Name && !importing(F.Entry))
        return usedAt(F.Entry);
  for (const auto &[Other, Renamed] : S.Renames)
    if (Other != Addr && Renamed == Name)
      return usedAt(Other);
  const auto &Named = S.symbolNames().ByName;
  for (auto [Sym, End] = Named.equal_range({Name.data(), Name.size()});
       Sym != End; ++Sym)
    if (Sym->second->Addr != Addr && !S.Renames.count(Sym->second->Addr) &&
        !importing(Sym->second->Addr))
      return usedAt(Sym->second->Addr);
  return std::nullopt;
}
} // namespace

int neverd_name_check(neverd_session_t Sess, neverd_va_t Addr,
                      const char *Name) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  (void)neverd_func_count(Sess);
  if (const auto Problem = nameProblem(*S, Addr, Name ? Name : "")) {
    S->setError(*Problem);
    return -1;
  }
  return 0;
}

int neverd_names_prepare(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return 0;
  (void)S->symbolNames();
  return 1;
}

int neverd_rename_func(neverd_session_t Sess, const char *OldName,
                       const char *NewName) {
  auto *S = toSession(Sess);
  if (!S->Loaded || !OldName || !NewName)
    return -1;
  (void)neverd_func_count(Sess);

  for (auto &F : S->Functions) {
    if (F.Name == OldName) {
      if (const auto Problem = nameProblem(*S, F.Entry, NewName)) {
        S->setError(*Problem);
        return -1;
      }
      const auto PreviousName = F.Name;
      const auto PreviousOrigin = F.Origin;
      const auto PreviousRenames = S->Renames;
      S->Renames[F.Entry] = NewName;
      S->forgetEmittedSources();
      F.Name = NewName;
      F.Origin = NameOrigin::User;
      S->functionListChanged();
      if (neverd_renames_save(Sess) != 0) {
        S->Renames = PreviousRenames;
        F.Name = PreviousName;
        F.Origin = PreviousOrigin;
        S->functionListChanged();
        return -1;
      }
      return 0;
    }
  }
  S->setError("function not found: " + std::string(OldName));
  return -1;
}

namespace neverd::sdk {
int renameAddress(Session &S, neverd_session_t Sess, va_t Addr,
                  llvm::StringRef Name, bool Persist) {
  S.clearError();
  if (!S.Loaded) {
    S.setError("no binary loaded");
    return -1;
  }
  (void)neverd_func_count(Sess);
  if (const auto Problem = nameProblem(S, Addr, Name)) {
    S.setError(*Problem);
    return -1;
  }
  if (!S.Img.readVA(Addr, 1)) {
    S.setError(vaHex(Addr) + " is not in the image");
    return -1;
  }
  const auto PreviousRenames = S.Renames;
  const auto PreviousOriginals = S.OriginalNames;
  if (Name.empty()) {
    S.Renames.erase(Addr);
  } else {
    // What the address was called before the user named it.
    if (!S.OriginalNames.count(Addr))
      if (const Symbol *Sym = S.Img.findSymbolAt(Addr); Sym && !Sym->IsFunc)
        S.OriginalNames[Addr] = Sym->Name;
    S.Renames[Addr] = Name.str();
  }
  S.forgetEmittedSources();
  // A function entry takes the name in the function list too.
  S.refreshFunctionNames();
  if (Persist && neverd_renames_save(Sess) != 0) {
    S.Renames = PreviousRenames;
    S.OriginalNames = PreviousOriginals;
    S.refreshFunctionNames();
    return -1;
  }
  return 0;
}
} // namespace neverd::sdk

int neverd_rename_addr(neverd_session_t Sess, neverd_va_t Addr,
                       const char *Name) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  return renameAddress(*S, Sess, Addr, Name ? Name : "", /*Persist=*/true);
}

// Unchanged kernel functions retain their pre-rename spelling in
// the function list itself, including any disambiguating suffix.
static std::string originalNameAt(neverd::sdk::Session &S, neverd_va_t Addr) {
  if (const auto It = S.OriginalNames.find(Addr); It != S.OriginalNames.end())
    return It->second;
  if (S.Img.AArch64LinuxKernel)
    if (const auto *F = S.listedFunctionAt(Addr))
      return F->LinkageName;
  return {};
}

const char *neverd_renames_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  llvm::json::Array Arr;
  for (const auto &[Addr, NewName] : S->Renames) {
    llvm::json::Object Obj;
    Obj["addr"] = vaHex(Addr);
    Obj["original"] = originalNameAt(*S, Addr);
    Obj["renamed"] = NewName;
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

int neverd_renames_save(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  ProjectWriteLock Lock(S->FilePath, S->projectNamespaceSuffix());
  if (!Lock) {
    S->setError("project writer unavailable: " + Lock.error());
    return -1;
  }
  const auto Path =
      project_files::path(S->projectInputPath(), project_files::File::Renames);
  llvm::json::Array Arr;
  for (const auto &[Addr, NewName] : S->Renames) {
    llvm::json::Object Obj;
    Obj["addr"] = vaHex(Addr);
    Obj["original"] = originalNameAt(*S, Addr);
    Obj["renamed"] = NewName;
    Arr.push_back(std::move(Obj));
  }
  return saveSidecar(S, Path, std::move(Arr), "renames") ? 0 : -1;
}

namespace {
/// Whether the list holds the names refreshFunctionNames derives from the
/// session's names and \p Signatures, so that only what moves changes.
bool namesAreDerived(
    const Session &S,
    const std::unordered_map<uint64_t, std::string> &Signatures) {
  const auto &Derived = S.NamesDerivedFrom;
  return Derived && Derived->Revision == S.FunctionListRevision &&
         Derived->List == S.Functions.data() &&
         Derived->Count == S.Functions.size() &&
         Derived->Renames == S.Renames && Derived->Signatures == Signatures;
}

/// What the list shows of the function at \p Addr, if one is there, now that
/// the user calls it \p Name, or nothing for null.  Whether it was one.
bool functionNameMoved(Session &S, va_t Addr, const std::string *Name) {
  const auto Function = S.functionIndexAt(Addr);
  if (!Function)
    return false;
  FuncInfo &F = S.Functions[*Function];
  // What finds it by name takes the name, where the list has no other of the
  // name given up.
  if (S.NameIndex && S.NameIndex->Revision == S.FunctionListRevision &&
      S.NameIndex->List == S.Functions.data() &&
      S.NameIndex->Count == S.Functions.size()) {
    const bool Alone = !S.NameIndex->Shared.contains(F.Name) ||
                       llvm::count_if(S.Functions, [&](const FuncInfo &Other) {
                         return Other.Name == F.Name;
                       }) == 1;
    if (Alone)
      S.NameIndex->FirstNamed.erase(F.Name);
    else
      S.NameIndex.reset();
  } else {
    S.NameIndex.reset();
  }
  if (Name) {
    F.Name = *Name;
    F.Origin = NameOrigin::User;
  } else {
    const auto Original = S.OriginalNames.find(Addr);
    F.Name =
        Original != S.OriginalNames.end() ? Original->second : F.LinkageName;
    F.Origin = F.ResolvedOrigin;
  }
  if (S.NameIndex) {
    // The first of the name in the list.
    const auto [Named, Inserted] =
        S.NameIndex->FirstNamed.try_emplace(F.Name, *Function);
    if (!Inserted) {
      S.NameIndex->Shared.insert(F.Name);
      if (*Function < Named->second)
        Named->second = *Function;
    }
    S.NameIndex->Spelled[*Function] = Session::spelledFunction(F);
  }
  return true;
}

/// A name changes neither the list's entries nor their order, so what finds
/// them stands, and what finds them by name took it (functionNameMoved).
void functionNamesMoved(Session &S) {
  const auto Previous = S.FunctionListRevision;
  S.functionListChanged();
  if (S.EntryIndex && S.EntryIndex->Revision == Previous)
    S.EntryIndex->Revision = S.FunctionListRevision;
  if (S.FunctionOrder && S.FunctionOrder->Revision == Previous)
    S.FunctionOrder->Revision = S.FunctionListRevision;
  if (S.NameIndex && S.NameIndex->Revision == Previous)
    S.NameIndex->Revision = S.FunctionListRevision;
  if (S.FunctionPages && S.FunctionPages->Revision == Previous)
    S.FunctionPages->Revision = S.FunctionListRevision;
  S.NamesDerivedFrom->Revision = S.FunctionListRevision;
}

/// Takes \p Renames as the session's names.
void takeRenames(Session &S, std::map<va_t, std::string> Renames) {
  S.forgetEmittedSources();
  // A list a rebuild would make reads the names taken as a rebuild would: a
  // selection keeps it (Session::functionListCurrent).
  const bool Current = S.functionListCurrent();
  auto Signatures = S.SigDB.buildNameMap();
  if (!namesAreDerived(S, Signatures)) {
    S.Renames = std::move(Renames);
    S.refreshFunctionNames(std::move(Signatures));
    if (Current)
      S.ListInputs->Renames = S.Renames;
    return;
  }
  bool FunctionNamed = false;
  const auto Moved = [&](va_t Addr, const std::string *Name) {
    FunctionNamed |= functionNameMoved(S, Addr, Name);
  };
  for (auto Old = S.Renames.begin(), New = Renames.begin();
       Old != S.Renames.end() || New != Renames.end();) {
    if (New == Renames.end() ||
        (Old != S.Renames.end() && Old->first < New->first)) {
      Moved(Old->first, nullptr);
      ++Old;
    } else if (Old == S.Renames.end() || New->first < Old->first) {
      Moved(New->first, &New->second);
      ++New;
    } else {
      if (Old->second != New->second)
        Moved(New->first, &New->second);
      ++Old;
      ++New;
    }
  }
  if (FunctionNamed)
    functionNamesMoved(S);
  S.NamesDerivedFrom->Renames = Renames;
  if (Current)
    S.ListInputs->Renames = Renames;
  S.Renames = std::move(Renames);
}
} // namespace

const char *neverd_rename_original(neverd_session_t Sess, neverd_va_t Addr) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  return dupStr(originalNameAt(*S, Addr));
}

int neverd_rename_take(neverd_session_t Sess, neverd_va_t Addr,
                       const char *Name) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return -1;
  S->clearError();
  S->forgetEmittedSources();
  // A list a rebuild would make reads the name taken as a rebuild would.
  const bool Current = S->functionListCurrent();
  auto Signatures = S->SigDB.buildNameMap();
  if (!namesAreDerived(*S, Signatures)) {
    if (Name)
      S->Renames[Addr] = Name;
    else
      S->Renames.erase(Addr);
    S->refreshFunctionNames(std::move(Signatures));
    if (Current)
      S->ListInputs->Renames = S->Renames;
    return 0;
  }
  if (Name) {
    const std::string &Taken = S->Renames[Addr] = Name;
    S->NamesDerivedFrom->Renames[Addr] = Taken;
    if (Current)
      S->ListInputs->Renames[Addr] = Taken;
    if (functionNameMoved(*S, Addr, &Taken))
      functionNamesMoved(*S);
  } else {
    S->Renames.erase(Addr);
    S->NamesDerivedFrom->Renames.erase(Addr);
    if (Current)
      S->ListInputs->Renames.erase(Addr);
    if (functionNameMoved(*S, Addr, nullptr))
      functionNamesMoved(*S);
  }
  return 0;
}

int neverd_renames_load(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  const auto Path =
      project_files::path(S->projectInputPath(), project_files::File::Renames);
  std::error_code EC;
  const bool Exists = std::filesystem::exists(Path, EC);
  if (EC) {
    S->setError("cannot inspect renames: " + EC.message());
    return -1;
  }
  if (!Exists) {
    takeRenames(*S, {});
    return 0;
  }
  std::ifstream In(Path);
  if (!In.is_open()) {
    S->setError("cannot read renames");
    return -1;
  }
  std::string Content = readSidecarText(In);
  auto Parsed = llvm::json::parse(Content);
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    S->setError("renames sidecar is not valid JSON");
    return -1;
  }
  auto *Arr = Parsed->getAsArray();
  if (!Arr)
    return -1;
  std::map<va_t, std::string> Renames;
  for (const auto &V : *Arr) {
    auto *Obj = V.getAsObject();
    const auto *AddrVal = Obj ? Obj->get("addr") : nullptr;
    const auto Renamed = Obj ? Obj->getString("renamed") : std::nullopt;
    const auto Addr = AddrVal ? parsePersistedAddress(*AddrVal) : std::nullopt;
    if (!Addr || !Renamed || !Renames.emplace(*Addr, Renamed->str()).second) {
      S->setError("renames sidecar has an invalid or duplicate row");
      return -1;
    }
  }
  takeRenames(*S, std::move(Renames));
  return 0;
}

// ===--------------------------------------------------------------------===//
// Function edits
// ===--------------------------------------------------------------------===//

static std::filesystem::path functionsPath(const Session *S) {
  return project_files::path(S->projectInputPath(),
                             project_files::File::Functions);
}

/// \p Color as "#RRGGBB".
static std::string colorText(uint32_t Color) {
  std::string Text =
      "#" + llvm::utohexstr(Color & 0xFFFFFF, /*LowerCase=*/false);
  Text.insert(1, 7 - Text.size(), '0');
  return Text;
}

/// The 0xRRGGBB color "#RRGGBB" spells, or none.
static std::optional<uint32_t> parseColor(llvm::StringRef Text) {
  uint32_t Color = 0;
  if (!Text.consume_front("#") || Text.size() != 6 ||
      Text.getAsInteger(16, Color))
    return std::nullopt;
  return Color;
}

/// The members of \p Attributes the user has stated, as Row's keys
/// (FunctionAttributes.def).
static void
writeFunctionAttributes(const Session::FunctionAttributes &Attributes,
                        llvm::json::Object &Row) {
#define NEVERD_FUNCTION_FLAG(Member, Key)                                      \
  if (Attributes.Member)                                                       \
    Row[Key] = *Attributes.Member;
#define NEVERD_FUNCTION_COLOR(Key)                                             \
  if (Attributes.Color)                                                        \
    Row[Key] = colorText(*Attributes.Color);
#define NEVERD_FUNCTION_TYPE(Member, Key)                                      \
  if (Attributes.Member)                                                       \
    Row[Key] = *Attributes.Member;
#include "neverd/sdk/FunctionAttributes.def"
}

/// Apply the attribute members \p Row holds to \p Attributes: a value
/// states one, null hands it back to analysis.  False, with \p Error, for a
/// member of the wrong type, and when \p Strict (an edit rather than a
/// sidecar row) for a key that names no attribute.
static bool readFunctionAttributes(const llvm::json::Object &Row,
                                   Session::FunctionAttributes &Attributes,
                                   bool Strict, std::string &Error) {
  for (const auto &[Key, Value] : Row) {
    const llvm::StringRef Name = Key;
    bool Known = false;
#define NEVERD_FUNCTION_FLAG(Member, KeyName)                                  \
  if (Name == KeyName) {                                                       \
    Known = true;                                                              \
    if (Value.kind() == llvm::json::Value::Null)                               \
      Attributes.Member.reset();                                               \
    else if (const auto Flag = Value.getAsBoolean())                           \
      Attributes.Member = *Flag;                                               \
    else {                                                                     \
      Error = std::string("\"") + KeyName + "\" is true, false or null";       \
      return false;                                                            \
    }                                                                          \
  }
#define NEVERD_FUNCTION_COLOR(KeyName)                                         \
  if (Name == KeyName) {                                                       \
    Known = true;                                                              \
    if (Value.kind() == llvm::json::Value::Null)                               \
      Attributes.Color.reset();                                                \
    else if (const auto Text = Value.getAsString(); Text && parseColor(*Text)) \
      Attributes.Color = *parseColor(*Text);                                   \
    else {                                                                     \
      Error = std::string("\"") + KeyName + "\" is \"#RRGGBB\" or null";       \
      return false;                                                            \
    }                                                                          \
  }
#define NEVERD_FUNCTION_TYPE(Member, KeyName)                                  \
  if (Name == KeyName) {                                                       \
    Known = true;                                                              \
    if (Value.kind() == llvm::json::Value::Null)                               \
      Attributes.Member.reset();                                               \
    else if (const auto Text = Value.getAsString();                            \
             Text && !Text->trim().empty() &&                                  \
             Text->size() <= kMaxFunctionDeclarationBytes)                     \
      Attributes.Member = Text->trim().str();                                  \
    else {                                                                     \
      Error =                                                                  \
          std::string("\"") + KeyName + "\" is a C declaration of at most " +  \
          std::to_string(kMaxFunctionDeclarationBytes) + " bytes, or null";    \
      return false;                                                            \
    }                                                                          \
  }
#include "neverd/sdk/FunctionAttributes.def"
    if (!Known && Strict) {
      Error = "unknown function attribute \"" + Name.str() + "\"";
      return false;
    }
  }
  return true;
}

/// The rows of the edits at entries from \p Begin, before \p End where given.
static llvm::json::Array functionEditRows(const Session *S, va_t Begin = 0,
                                          std::optional<va_t> End = {}) {
  std::set<va_t> Entries;
  for (auto It = S->FunctionEdits.lower_bound(Begin);
       It != S->FunctionEdits.end() && (!End || It->first < *End); ++It)
    Entries.insert(It->first);
  for (auto It = S->FunctionAttributeEdits.lower_bound(Begin);
       It != S->FunctionAttributeEdits.end() && (!End || It->first < *End);
       ++It)
    Entries.insert(It->first);
  llvm::json::Array Rows;
  for (const va_t Entry : Entries) {
    llvm::json::Object Row{{"addr", vaHex(Entry)}};
    if (const auto Edit = S->FunctionEdits.find(Entry);
        Edit != S->FunctionEdits.end())
      Row["state"] = Edit->second ? "created" : "deleted";
    if (const auto Attributes = S->FunctionAttributeEdits.find(Entry);
        Attributes != S->FunctionAttributeEdits.end())
      writeFunctionAttributes(Attributes->second, Row);
    Rows.push_back(std::move(Row));
  }
  return Rows;
}

/// Analysis reads what the user states of which functions return: give the
/// statements to the image and restart analysis.  Discovery follows a call
/// only into code that runs after it, so the functions it found are found
/// again.  That decodes with a decoder the load already initialized for the
/// image, so it cannot fail once the edit is made.
static void restartWithUserNoReturn(neverd_session_t Sess, Session *S) {
  const bool Discovered = S->DiscoveredFunctions.has_value();
  S->imageChanged();
  S->applyUserNoReturn();
  S->DiscoveredFunctions.reset();
  S->ProgramMainFound.reset();
  S->invalidatePipeline();
  if (Discovered)
    (void)neverd_session_discover_functions(Sess);
}

int neverd_func_create(neverd_session_t Sess, neverd_va_t Entry) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  const Segment *Code = S->Img.getSegmentFor(Entry);
  if (!Code || !Code->isExecutable()) {
    S->setError(vaHex(Entry) + " is not in executable code");
    return -1;
  }
  // The user's last edit at an address decides over the image, the detector
  // and analysis, so a deleted function made again is a created one.
  if (!S->isDeletedFunction(Entry)) {
    (void)S->synchronizeFunctions();
    for (const FuncInfo &F : S->Functions)
      if (F.Entry == Entry) {
        S->setError("a function already starts at " + vaHex(Entry));
        return -1;
      }
  }
  S->FunctionEdits[Entry] = true;
  S->ImmediateIndex = {};
  S->invalidatePipeline();
  return 0;
}

int neverd_func_delete(neverd_session_t Sess, neverd_va_t Entry) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  (void)S->synchronizeFunctions();
  if (llvm::none_of(S->Functions,
                    [&](const FuncInfo &F) { return F.Entry == Entry; })) {
    S->setError("no function starts at " + vaHex(Entry));
    return -1;
  }
  // Recorded for a created function too: the image, the detector or analysis
  // may find a function there as well.
  S->FunctionEdits[Entry] = false;
  S->ImmediateIndex = {};
  // What the user stated of the function goes with it, as in IDA.
  const auto Attributes = S->FunctionAttributeEdits.find(Entry);
  const bool StatedNoReturn = Attributes != S->FunctionAttributeEdits.end() &&
                              Attributes->second.NoReturn.has_value();
  if (Attributes != S->FunctionAttributeEdits.end())
    S->FunctionAttributeEdits.erase(Attributes);
  if (StatedNoReturn)
    restartWithUserNoReturn(Sess, S);
  else
    S->invalidatePipeline();
  return 0;
}

const char *neverd_functions_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  return dupStr(jsonToString(llvm::json::Value(functionEditRows(S))));
}

const char *neverd_functions_range_json(neverd_session_t Sess,
                                        neverd_va_t Begin, neverd_va_t End) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  return dupStr(jsonToString(llvm::json::Value(
      Begin < End ? functionEditRows(S, Begin, End) : llvm::json::Array())));
}

int neverd_functions_save(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  ProjectWriteLock Lock(S->FilePath, S->projectNamespaceSuffix());
  if (!Lock) {
    S->setError("project writer unavailable: " + Lock.error());
    return -1;
  }
  return saveSidecar(S, functionsPath(S), functionEditRows(S), "function edits")
             ? 0
             : -1;
}

int neverd_functions_load(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  const auto Path = functionsPath(S);
  std::error_code EC;
  const bool Exists = std::filesystem::exists(Path, EC);
  if (EC) {
    S->setError("cannot inspect function edits: " + EC.message());
    return -1;
  }
  std::map<va_t, bool> Edits;
  std::map<va_t, Session::FunctionAttributes> AttributeEdits;
  if (Exists) {
    std::ifstream In(Path);
    if (!In.is_open()) {
      S->setError("cannot read function edits");
      return -1;
    }
    const std::string Content = readSidecarText(In);
    auto Parsed = llvm::json::parse(Content);
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      S->setError("function edits sidecar is not valid JSON");
      return -1;
    }
    const auto *Rows = Parsed->getAsArray();
    if (!Rows) {
      S->setError("function edits sidecar is not an array");
      return -1;
    }
    for (const auto &Row : *Rows) {
      const auto *Object = Row.getAsObject();
      const llvm::json::Value *Address = Object ? Object->get("addr") : nullptr;
      const auto State = Object ? Object->getString("state") : std::nullopt;
      const auto Entry =
          Address ? parsePersistedAddress(*Address) : std::optional<va_t>();
      // A row edits whether a function starts there, what it is, or both.
      Session::FunctionAttributes Attributes;
      std::string Error;
      if (!Entry || (State && *State != "created" && *State != "deleted") ||
          !readFunctionAttributes(*Object, Attributes, /*Strict=*/false,
                                  Error) ||
          (!State && Attributes.empty())) {
        S->setError("function edits sidecar has an invalid row");
        return -1;
      }
      if (State)
        Edits[*Entry] = *State == "created";
      if (!Attributes.empty())
        AttributeEdits[*Entry] = Attributes;
    }
  }
  // What analysis reads: whether functions start there and return.  A
  // declaration changes no more than the decompiler's text, and a note nothing.
  const bool Changed = Edits != S->FunctionEdits;
  const std::map<va_t, std::string> DeclarationsBefore =
      S->functionDeclarations();
  S->FunctionEdits = std::move(Edits);
  S->FunctionAttributeEdits = std::move(AttributeEdits);
  // A load replaces the image, which holds what analysis reads of them.
  const std::map<va_t, bool> NoReturnBefore = S->Img.UserNoReturn;
  S->applyUserNoReturn();
  if (S->Img.UserNoReturn != NoReturnBefore)
    restartWithUserNoReturn(Sess, S);
  else if (Changed)
    S->invalidatePipeline();
  else if (S->functionDeclarations() != DeclarationsBefore)
    S->declarationsChanged();
  return 0;
}

int neverd_func_edit(neverd_session_t Sess, neverd_va_t Entry,
                     const char *Row) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  auto Parsed = llvm::json::parse(Row ? Row : "");
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    S->setError("a function edit is a JSON object");
    return -1;
  }
  const auto *Object = Parsed->getAsObject();
  if (!Object) {
    S->setError("a function edit is a JSON object");
    return -1;
  }
  (void)S->synchronizeFunctions();
  if (llvm::none_of(S->Functions,
                    [&](const FuncInfo &F) { return F.Entry == Entry; })) {
    S->setError("no function starts at " + vaHex(Entry));
    return -1;
  }
  Session::FunctionAttributes Attributes;
  if (const auto It = S->FunctionAttributeEdits.find(Entry);
      It != S->FunctionAttributeEdits.end())
    Attributes = It->second;
  std::string Error;
  if (!readFunctionAttributes(*Object, Attributes, /*Strict=*/true, Error)) {
    S->setError(Error);
    return -1;
  }
  const auto Before = S->FunctionAttributeEdits.find(Entry);
  const std::optional<bool> OldNoReturn =
      Before == S->FunctionAttributeEdits.end() ? std::nullopt
                                                : Before->second.NoReturn;
  const std::optional<std::string> OldType =
      Before == S->FunctionAttributeEdits.end() ? std::nullopt
                                                : Before->second.Type;
  // A declaration must read against the local types as they are now.
  if (Attributes.Type && Attributes.Type != OldType &&
      !S->checkFunctionDeclaration(*Attributes.Type, Error)) {
    S->setError(Error);
    return -1;
  }
  if (Attributes.empty())
    S->FunctionAttributeEdits.erase(Entry);
  else
    S->FunctionAttributeEdits[Entry] = Attributes;
  // Whether a function returns decides how every call to it ends; the notes
  // change nothing analysis reads. A declaration can change the arguments
  // read by callers, even when it hides no named prototype.
  if (Attributes.NoReturn != OldNoReturn)
    restartWithUserNoReturn(Sess, S);
  else if (Attributes.Type != OldType)
    S->declarationsChanged();
  return 0;
}

const char *neverd_func_attributes_json(neverd_session_t Sess,
                                        neverd_va_t Entry) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  (void)S->synchronizeFunctions();
  const auto Function = llvm::find_if(
      S->Functions, [&](const FuncInfo &F) { return F.Entry == Entry; });
  if (Function == S->Functions.end()) {
    S->setError("no function starts at " + vaHex(Entry));
    return nullptr;
  }
  Session::FunctionAttributes Stated;
  if (const auto It = S->FunctionAttributeEdits.find(Entry);
      It != S->FunctionAttributeEdits.end())
    Stated = It->second;

  // Analysis' own answers come from the function's CFG: the pipeline's when
  // it has one, else one built for the question, so asking never analyzes
  // the whole program.
  const Arch A = S->Img.Arch;
  const bool Native =
      A == Arch::X86 || A == Arch::X64 || A == Arch::ARM || A == Arch::AArch64;
  const LowFunc *Low = S->PipeRan ? S->findLowFunc(Entry) : nullptr;
  std::set<va_t> Entries;
  for (const FuncInfo &F : S->Functions)
    Entries.insert(F.Entry);
  InternalNoReturnIndex Prover(S->Img, &Entries, nullptr, nullptr, nullptr);
  LowFunc Built;
  if (!Low && Native) {
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    Builder.setNoReturnCalleeProver(&Prover, 0);
    Built = Builder.build(S->Img, S->Dec, Entry, Function->Name);
    Low = &Built;
  }

  llvm::json::Object Row{{"addr", vaHex(Entry)},
                         {"name", jsonSafeText(Function->Name)},
                         {"start", vaHex(Entry)}};
  Row["end"] = Function->Size ? llvm::json::Value(vaHex(Entry + Function->Size))
                              : llvm::json::Value(nullptr);
  // A call to the function ends where its name or its body says so.
  if (Stated.NoReturn)
    Row["noreturn"] = *Stated.NoReturn;
  else if (Low)
    // Its tail calls are judged as its calls are.
    Row["noreturn"] =
        libc::isNoReturnTarget(S->Img, Entry) ||
        lowFunctionNeverReturns(*Low, A, [&](va_t Target) {
          return calleeNeverReturns(S->Img, Target, nullptr, &Prover, 0);
        });
  else
    Row["noreturn"] = nullptr;
  // A whole-function recognition is analysis' library function, as a FLIRT
  // match is IDA's; unknown until the pipeline has recognized libraries.
  if (Stated.Library) {
    Row["library"] = *Stated.Library;
  } else if (S->SigDB.featurePacks().empty()) {
    Row["library"] = false;
  } else if (S->PipeRan && S->PipeResult.Success &&
             S->PipelineFeatureGeneration == S->SigDB.featureGeneration()) {
    bool Library = false;
    if (const auto It = S->PipeResult.LibraryRecognitionsByFunction.find(Entry);
        It != S->PipeResult.LibraryRecognitionsByFunction.end())
      for (const size_t Index : It->second)
        Library |= S->PipeResult.LibraryRecognitions[Index].Scope ==
                   sigs::LibraryFeatureScope::WholeFunction;
    Row["library"] = Library;
  } else {
    Row["library"] = nullptr;
  }
  // No loader records a symbol's linkage, so only the user says a function
  // is static.
  Row["static"] = Stated.Static ? llvm::json::Value(*Stated.Static)
                                : llvm::json::Value(nullptr);
  Row["color"] = Stated.Color ? llvm::json::Value(colorText(*Stated.Color))
                              : llvm::json::Value(nullptr);
  Row["type"] = Stated.Type ? llvm::json::Value(jsonSafeText(*Stated.Type))
                            : llvm::json::Value(nullptr);
  // x86 `ret imm` pops the caller's arguments; no other target does.
  Row["purged_bytes"] = (A == Arch::X86 || A == Arch::X64) && Low
                            ? llvm::json::Value(Low->CalleePopBytes)
                            : llvm::json::Value(nullptr);
  llvm::json::Object StatedRow;
  writeFunctionAttributes(Stated, StatedRow);
  Row["stated"] = std::move(StatedRow);
  return dupStr(jsonToString(llvm::json::Value(std::move(Row))));
}

// ===--------------------------------------------------------------------===//
// Data items
// ===--------------------------------------------------------------------===//

namespace {
#define NEVERD_DATA_ITEM_KIND(Id, Spelling)                                    \
  constexpr llvm::StringLiteral Id(Spelling);
#include "neverd/DataNames.def"

/// The bytes of a value of the size \p Kind names (`qword`), or 0.
uint64_t sizedItemBytes(llvm::StringRef Kind) {
#define NEVERD_DATA_SIZE_NAME(SizeKeyword, Bytes, Prefix)                      \
  if (Kind == SizeKeyword)                                                     \
    return Bytes;
#include "neverd/DataNames.def"
  return 0;
}

std::filesystem::path itemsPath(const Session *S) {
  return project_files::path(S->projectInputPath(), project_files::File::Items);
}

#define NEVERD_OPERAND_BASE(Id, Spelling)                                      \
  constexpr llvm::StringLiteral k##Id##Base(Spelling);
#include "neverd/OperandFormats.def"

std::filesystem::path operandsPath(const Session *S) {
  return project_files::path(S->projectInputPath(),
                             project_files::File::Operands);
}

bool isOperandBase(llvm::StringRef Base) {
#define NEVERD_OPERAND_BASE(Id, Spelling)                                      \
  if (Base == Spelling)                                                        \
    return true;
#include "neverd/OperandFormats.def"
  return false;
}

/// The format \p Object describes, or none with \p Error.
std::optional<Session::OperandFormat>
parseOperandFormat(const llvm::json::Object &Object, std::string &Error) {
  Session::OperandFormat Format;
  const auto Base = Object.getString("base");
  if (!Base || !isOperandBase(*Base)) {
    Error = "an operand's base is number, hex, decimal, binary, char, offset, "
            "struct or enum";
    return std::nullopt;
  }
  Format.Base = Base->str();
  for (const auto &[Key, Field] : {std::pair{"negate", &Format.Negate},
                                   std::pair{"invert", &Format.Invert}})
    if (const llvm::json::Value *Value = Object.get(Key)) {
      const auto Flag = Value->getAsBoolean();
      if (!Flag) {
        Error = std::string(Key) + " is true or false";
        return std::nullopt;
      }
      *Field = *Flag;
    }
  const llvm::json::Value *Type = Object.get("type");
  const llvm::json::Value *Delta = Object.get("delta");
  if (Format.Base == "enum") {
    const auto Name = Object.getString("type");
    const auto Flags = Object.getBoolean("flags");
    if (!Name || Name->empty() || Name->size() > kMaxOperandTypeNameBytes ||
        Format.Negate || Format.Invert || Delta ||
        (Object.get("flags") && !Flags)) {
      Error = "An enum operand requires a type and optional flags mode";
      return {};
    }
    Format.Type = Name->str();
    Format.Delta = Flags.value_or(false) ? 1 : 0;
    return Format;
  }
  if (Object.get("flags")) {
    Error = "only an enum operand has a flags mode";
    return std::nullopt;
  }
  if (Format.Base != kStructBase) {
    if (Type || Delta) {
      Error = "only a structure offset names a type and a delta";
      return std::nullopt;
    }
    return Format;
  }
  // The member a structure offset names has no sign of its own to change.
  const std::optional<llvm::StringRef> Name =
      Type ? Type->getAsString() : std::nullopt;
  const std::optional<int64_t> Bytes =
      Delta ? Delta->getAsInteger() : std::optional<int64_t>(0);
  if (!Name || Name->empty() || Name->size() > kMaxOperandTypeNameBytes ||
      !Bytes || Format.Negate || Format.Invert) {
    Error = "a structure offset names its local type, an integer delta, and "
            "neither negates nor inverts";
    return std::nullopt;
  }
  Format.Type = Name->str();
  Format.Delta = *Bytes;
  return Format;
}

llvm::json::Array operandFormatRows(const Session *S) {
  llvm::json::Array Rows;
  for (const auto &[Addr, Operands] : S->OperandFormats) {
    llvm::json::Array List;
    for (const auto &[Index, Format] : Operands) {
      llvm::json::Object Entry{{"operand", static_cast<int64_t>(Index)},
                               {"base", Format.Base},
                               {"negate", Format.Negate},
                               {"invert", Format.Invert}};
      if (Format.Base == "enum") {
        Entry["type"] = jsonSafeText(Format.Type);
        Entry["flags"] = Format.Delta != 0;
      }
      if (Format.Base == kStructBase) {
        Entry["type"] = jsonSafeText(Format.Type);
        Entry["delta"] = Format.Delta;
      }
      List.push_back(std::move(Entry));
    }
    Rows.push_back(llvm::json::Object{{"addr", vaHex(Addr)},
                                      {"operands", std::move(List)}});
  }
  return Rows;
}

/// The item \p Row describes at \p Addr, checked against the image; none
/// with \p Error.
std::optional<Session::DataItem> parseDataItem(const Session &S, va_t Addr,
                                               const llvm::json::Object &Row,
                                               std::string &Error) {
  Session::DataItem Item;
  const auto Kind = Row.getString("kind");
  if (!Kind) {
    Error = "a data item needs a kind";
    return std::nullopt;
  }
  Item.Kind = Kind->str();
  const auto Size = Row.getInteger("size");
  if (Row.get("size") && !Size) {
    Error = "a data item's size must be an integer";
    return std::nullopt;
  }
  std::optional<strings::Encoding> Encoding;
  if (const uint64_t Bytes = sizedItemBytes(*Kind)) {
    if (Size && static_cast<uint64_t>(*Size) != Bytes) {
      Error = Item.Kind + " takes " + std::to_string(Bytes) + " bytes";
      return std::nullopt;
    }
    Item.Size = Bytes;
  } else if (*Kind == "array") {
    const auto Width = Row.getInteger("element_size");
    const auto Count = Row.getInteger("count");
    if (!Width || !Count || *Width < 1 ||
        *Width > ::neverd::sdk::kMaxDataItemArrayElementBytes || *Count < 1 ||
        *Count > ::neverd::sdk::kMaxDataItemArrayElements ||
        uint64_t(*Width) * uint64_t(*Count) >
            ::neverd::sdk::kMaxDataItemArrayBytes) {
      Error =
          "An array needs a bounded element width and count (at most 64 MiB)";
      return {};
    }
    Item.ElementSize = *Width;
    Item.Count = *Count;
    Item.Size = Item.ElementSize * Item.Count;
    Item.Type = Row.getString("type").value_or("").str();
    if ((Row.get("type") && !Row.getString("type")) ||
        (Size && uint64_t(*Size) != Item.Size) ||
        Item.Type.size() >
            ::neverd::sdk::
                kNeverDCAPIPersistParseDataItemArrayTypeItemTypeSizeLimit ||
        (Item.Type.empty() && Item.ElementSize != 1 && Item.ElementSize != 2 &&
         Item.ElementSize != 4 && Item.ElementSize != 8)) {
      Error = "Array extent must match its element layout and count";
      return {};
    }
  } else if (*Kind == "alignment") {
    const auto Align = Row.getInteger("alignment");
    if (!Align || *Align < 2 || *Align > ::neverd::sdk::kMaxDataItemAlignment ||
        (*Align & (*Align - 1)) || !Size || *Size < 1 || *Size > *Align ||
        Addr > UINT64_MAX - uint64_t(*Size) || (Addr + *Size) % *Align) {
      Error = "Alignment needs a bounded power of two and a span ending on its "
              "boundary";
      return {};
    }
    Item.Size = *Size;
    Item.Alignment = *Align;
  } else if (*Kind == StringItemKind) {
    const auto Name = Row.getString("encoding");
    Encoding = Name ? strings::encodingNamed(*Name) : std::nullopt;
    if (!Encoding) {
      Error = "a string item needs a known encoding";
      return std::nullopt;
    }
    Item.Encoding = strings::encodingName(*Encoding).str();
    const unsigned Unit = strings::encodingUnitBytes(*Encoding);
    if (!Size || *Size < Unit || *Size % Unit) {
      Error = "a string item needs its size in whole units, its terminator "
              "included";
      return std::nullopt;
    }
    Item.Size = static_cast<uint64_t>(*Size);
  } else if (*Kind == UndefinedItemKind) {
    if (!Size || *Size < 1) {
      Error = "an undefined item needs its size";
      return std::nullopt;
    }
    Item.Size = static_cast<uint64_t>(*Size);
  } else if (*Kind == CodeItemKind) {
    // The SDK owns instruction validation for both new definitions and
    // persisted rows. Do not trust a size supplied by a frontend or sidecar.
    const Segment *Seg = S.Img.getSegmentFor(Addr);
    if (!Seg || !S.Img.isCodeAddress(Addr) || Addr < Seg->VA ||
        Addr - Seg->VA >= Seg->Data.size()) {
      Error = "code needs file-backed executable bytes";
      return std::nullopt;
    }
    const size_t Offset = static_cast<size_t>(Addr - Seg->VA);
    const size_t Available = static_cast<size_t>(
        std::min<uint64_t>(Seg->Data.size() - Offset, Seg->Size - Offset));
    Decoder Dec;
    if (!Dec.init(S.Img) || !Dec.selectMode(S.Img, Addr)) {
      Error = "unknown or conflicting native instruction mode";
      return std::nullopt;
    }
    DecodedInsn Insn{};
    const int Bytes = Dec.decodeOne(
        Seg->Data.data() + Offset, std::min<size_t>(Available, 16), Addr, Insn);
    if (Bytes <= 0 || !S.Img.isCodeRange(Addr, Bytes) ||
        (S.Img.Arch == Arch::ARM &&
         S.Img.instructionModeAt(Addr + Bytes - 1, Dec.currentMode()) !=
             Dec.currentMode())) {
      Error = "invalid or truncated instruction at " + vaHex(Addr);
      return std::nullopt;
    }
    if (Size && *Size != Bytes) {
      Error = "code size must match its decoded instruction";
      return std::nullopt;
    }
    Item.Size = static_cast<uint64_t>(Bytes);
  } else {
    Error = "unknown data item kind '" + Item.Kind + "'";
    return std::nullopt;
  }
  const Segment *Seg = S.Img.getSegmentFor(Addr);
  if (!Seg || Addr < Seg->VA || Item.Size > Seg->VA + Seg->Size - Addr) {
    Error = vaHex(Addr) + " to " + vaHex(Addr + Item.Size) +
            " is not in one segment";
    return std::nullopt;
  }
  if ((Item.Kind == "array" || Item.Kind == "alignment") &&
      (Addr - Seg->VA > Seg->Data.size() ||
       Item.Size > Seg->Data.size() - (Addr - Seg->VA))) {
    Error = "The complete definition needs initialized file-backed bytes";
    return {};
  }
  if (Encoding) {
    // The string's last code unit is its terminator.
    const unsigned Unit = strings::encodingUnitBytes(*Encoding);
    const uint8_t *Last = S.Img.readVA(Addr + Item.Size - Unit, Unit);
    if (!Last || !std::all_of(Last, Last + Unit,
                              [](uint8_t Byte) { return Byte == 0; })) {
      Error = "the string at " + vaHex(Addr) + " does not end in a zero unit";
      return std::nullopt;
    }
  }
  return Item;
}

/// The address of an item in \p Items other than \p Except that shares a
/// byte with [\p Addr, \p Addr + \p Size).
std::optional<va_t>
overlappingItem(const std::map<va_t, Session::DataItem> &Items, va_t Addr,
                uint64_t Size, va_t Except) {
  auto It = Items.upper_bound(Addr);
  if (It != Items.begin()) {
    const auto Before = std::prev(It);
    if (Before->first != Except && Before->first + Before->second.Size > Addr)
      return Before->first;
  }
  for (; It != Items.end() && It->first < Addr + Size; ++It)
    if (It->first != Except)
      return It->first;
  return std::nullopt;
}

llvm::json::Object dataItemRow(va_t Addr, const Session::DataItem &Item) {
  llvm::json::Object Row{{"addr", vaHex(Addr)},
                         {"kind", Item.Kind},
                         {"size", static_cast<int64_t>(Item.Size)}};
  if (!Item.Encoding.empty())
    Row["encoding"] = Item.Encoding;
  if (Item.Kind == "array") {
    Row["element_size"] = Item.ElementSize;
    Row["count"] = Item.Count;
    if (!Item.Type.empty())
      Row["type"] = Item.Type;
  }
  if (Item.Kind == "alignment")
    Row["alignment"] = Item.Alignment;
  return Row;
}

llvm::json::Array dataItemRows(const Session *S) {
  llvm::json::Array Rows;
  for (const auto &[Addr, Item] : S->DataItems)
    Rows.push_back(dataItemRow(Addr, Item));
  return Rows;
}
} // namespace

int neverd_item_set(neverd_session_t Sess, neverd_va_t Addr,
                    const char *RowJson) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  auto Parsed = llvm::json::parse(RowJson ? RowJson : "");
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    S->setError("a data item is a JSON object");
    return -1;
  }
  const auto *Row = Parsed->getAsObject();
  if (!Row) {
    S->setError("a data item is a JSON object");
    return -1;
  }
  std::string Error;
  auto Item = parseDataItem(*S, Addr, *Row, Error);
  if (!Item) {
    S->setError(Error);
    return -1;
  }
  if (Item->Kind == "array" || Item->Kind == "alignment") {
    if (neverd_session_discover_functions(Sess) < 0 ||
        !S->synchronizeFunctions())
      return -1;
    for (unsigned Prepared = 0;; ++Prepared) {
      for (const auto &F : S->Functions)
        if ((F.Entry >= Addr && F.Entry - Addr < Item->Size) ||
            (Addr > F.Entry && Addr - F.Entry < F.Size)) {
          S->setError(
              "The data definition overlaps a function; remove its code "
              "ownership first");
          return -1;
        }
      // Cold CLI/SDK sessions may know only an entry. A zero size is not
      // evidence that the following bytes are data. Recover the same extent
      // a prepared workbench uses before admitting an executable span.
      const auto Unknown = std::find_if(
          S->Functions.begin(), S->Functions.end(), [&](const auto &F) {
            return F.Entry < Addr && F.Size == 0 &&
                   S->Img.getSegmentFor(F.Entry) == S->Img.getSegmentFor(Addr);
          });
      if (Unknown == S->Functions.end())
        break;
      const va_t Entry = Unknown->Entry;
      if (Prepared >= 32 || !neverd_prepare_function_view(Sess, Entry, "low") ||
          !S->synchronizeFunctions() ||
          std::any_of(
              S->Functions.begin(), S->Functions.end(),
              [&](const auto &F) { return F.Entry == Entry && F.Size == 0; })) {
        S->setError("Cannot establish code ownership for this data span; "
                    "set the function's end or remove its code ownership");
        return -1;
      }
    }
    if (!Item->Type.empty()) {
      const auto *Library = S->readLocalTypes();
      const auto *Type = Library ? Library->find(Item->Type) : nullptr;
      const auto Width =
          Type ? Library->sizeOf(*types::makeNamed(Type->Name, Type->Kind))
               : std::nullopt;
      if (!Width || *Width != Item->ElementSize) {
        S->setError("The array element width differs from its current local "
                    "type layout");
        return -1;
      }
    }
  }
  // An item replaces the one at its address. Bytes the user undefined give
  // way to it and stay undefined around it; it shares no byte with any other
  // item.
  const va_t End = Addr + Item->Size;
  std::vector<va_t> Carved;
  std::vector<std::pair<va_t, uint64_t>> Pieces;
  auto It = S->DataItems.upper_bound(Addr);
  if (It != S->DataItems.begin() &&
      std::prev(It)->first + std::prev(It)->second.Size > Addr)
    --It;
  for (; It != S->DataItems.end() && It->first < End; ++It) {
    const auto &[At, Other] = *It;
    if (Other.Kind != UndefinedItemKind) {
      if (At == Addr)
        continue;
      S->setError(vaHex(Addr) + " overlaps the item at " + vaHex(At));
      return -1;
    }
    Carved.push_back(At);
    if (At < Addr)
      Pieces.emplace_back(At, Addr - At);
    if (At + Other.Size > End)
      Pieces.emplace_back(End, At + Other.Size - End);
  }
  for (const va_t At : Carved)
    S->DataItems.erase(At);
  for (const auto &[At, Size] : Pieces)
    S->DataItems[At] = {std::string(UndefinedItemKind), Size, {}};
  S->DataItems[Addr] = std::move(*Item);
  return 0;
}

int neverd_item_clear(neverd_session_t Sess, neverd_va_t Addr) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->DataItems.erase(Addr)) {
    S->setError("no data item starts at " + vaHex(Addr));
    return -1;
  }
  return 0;
}

int neverd_operand_format_set(neverd_session_t Sess, neverd_va_t Addr,
                              int Operand, const char *FormatJson) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  if (Operand < 0 || Operand >= kMaxFormattedOperands) {
    S->setError("an operand index is 0 to 7");
    return -1;
  }
  if (!S->Img.readVA(Addr, 1)) {
    S->setError(vaHex(Addr) + " is not in the image");
    return -1;
  }
  // Formats belong to instructions, which lie in executable code.
  if (llvm::none_of(S->Img.Segments, [&](const Segment &Seg) {
        return Seg.isExecutable() && Seg.contains(Addr);
      })) {
    S->setError(vaHex(Addr) + " is not in executable code");
    return -1;
  }
  std::optional<Session::OperandFormat> Format;
  if (FormatJson) {
    auto Parsed = llvm::json::parse(FormatJson);
    const auto *Object = Parsed ? Parsed->getAsObject() : nullptr;
    if (!Object) {
      if (!Parsed)
        llvm::consumeError(Parsed.takeError());
      S->setError("an operand format is a JSON object");
      return -1;
    }
    std::string Error;
    Format = parseOperandFormat(*Object, Error);
    if (!Format) {
      S->setError(Error);
      return -1;
    }
    if (Format->Base == "enum") {
      // An enumerator stands for an immediate the decoder types, as the
      // operand the client counted spells it.
      const auto *Seg = S->Img.getSegmentFor(Addr);
      Decoder Dec;
      DecodedInsn Insn{};
      std::optional<NativeImmediate> Selected;
      std::string Unselected = "Select an actual decoded immediate operand";
      if (S->Img.Arch == Arch::SBF || S->Img.Arch == Arch::EVM)
        Selected = bytecodeImmediateAt(*S, Addr, unsigned(Operand), Unselected);
      else if (Seg && Addr - Seg->VA < Seg->Data.size() && Dec.init(S->Img) &&
               Dec.selectMode(S->Img, Addr) &&
               Dec.decodeOne(
                   Seg->Data.data() + (Addr - Seg->VA),
                   std::min<size_t>(16, Seg->Data.size() - (Addr - Seg->VA)),
                   Addr, Insn) &&
               Insn.Raw && Insn.Raw->detail)
        Selected = nativeImmediateAt(
            describeNativeOperands(Dec, Insn, S->Img.Arch, false), Insn,
            S->Img.Arch, unsigned(Operand));
      if (!Selected) {
        S->setError(Unselected);
        return -1;
      }
      const auto Value = "0x" + llvm::utohexstr(Selected->Value);
      const auto *Checked =
          neverd_enum_value_json(Sess, Format->Type.c_str(), Value.c_str(),
                                 Selected->Bits, Format->Delta != 0);
      if (!Checked)
        return -1;
      neverd_free_string(Checked);
    }
    // A structure offset names a structure or union of the program's local
    // types, which a sidecar read later may no longer have; the listing then
    // shows the number.
    if (Format->Base == kStructBase) {
      const types::TypeLibrary *Library = S->readLocalTypes();
      if (!Library)
        return -1;
      const types::LocalType *Record = Library->resolve(Format->Type);
      if (!Record || !Record->Record || !Record->Record->Defined ||
          (Record->Kind != types::TypeKind::Struct &&
           Record->Kind != types::TypeKind::Union)) {
        S->setError("no structure or union named " +
                    jsonSafeText(Format->Type));
        return -1;
      }
    }
  }
  // The listing's own spelling is no format of the user's.
  auto &Operands = S->OperandFormats[Addr];
  if (!Format ||
      (Format->Base == kNumberBase && !Format->Negate && !Format->Invert))
    Operands.erase(static_cast<unsigned>(Operand));
  else
    Operands[static_cast<unsigned>(Operand)] = std::move(*Format);
  if (Operands.empty())
    S->OperandFormats.erase(Addr);
  return 0;
}

const char *neverd_operand_formats_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  return dupStr(jsonToString(llvm::json::Value(operandFormatRows(S))));
}

int neverd_operand_formats_save(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  ProjectWriteLock Lock(S->FilePath, S->projectNamespaceSuffix());
  if (!Lock) {
    S->setError("project writer unavailable: " + Lock.error());
    return -1;
  }
  return saveSidecar(S, operandsPath(S), operandFormatRows(S),
                     "operand formats")
             ? 0
             : -1;
}

int neverd_operand_formats_load(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  const auto Path = operandsPath(S);
  std::error_code EC;
  const bool Exists = std::filesystem::exists(Path, EC);
  if (EC) {
    S->setError("cannot inspect operand formats: " + EC.message());
    return -1;
  }
  std::map<va_t, std::map<unsigned, Session::OperandFormat>> Formats;
  if (Exists) {
    std::ifstream In(Path);
    if (!In.is_open()) {
      S->setError("cannot read operand formats");
      return -1;
    }
    const std::string Content = readSidecarText(In);
    auto Parsed = llvm::json::parse(Content);
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      S->setError("operand formats sidecar is not valid JSON");
      return -1;
    }
    const auto *Rows = Parsed->getAsArray();
    if (!Rows) {
      S->setError("operand formats sidecar is not an array");
      return -1;
    }
    for (const auto &Value : *Rows) {
      const auto *Row = Value.getAsObject();
      const llvm::json::Value *Address = Row ? Row->get("addr") : nullptr;
      const auto Addr =
          Address ? parsePersistedAddress(*Address) : std::optional<va_t>();
      const auto *Operands = Row ? Row->getArray("operands") : nullptr;
      if (!Addr || !Operands) {
        S->setError("operand formats sidecar has an invalid row");
        return -1;
      }
      for (const auto &Entry : *Operands) {
        const auto *Object = Entry.getAsObject();
        const auto Index =
            Object ? Object->getInteger("operand") : std::nullopt;
        std::string Error;
        auto Format =
            Object ? parseOperandFormat(*Object, Error) : std::nullopt;
        if (!Index || *Index < 0 || *Index >= kMaxFormattedOperands ||
            !Format) {
          S->setError("operand formats sidecar has an invalid operand" +
                      (Error.empty() ? std::string() : ": " + Error));
          return -1;
        }
        Formats[*Addr][static_cast<unsigned>(*Index)] = std::move(*Format);
      }
    }
  }
  S->OperandFormats = std::move(Formats);
  return 0;
}

const char *neverd_items_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  return dupStr(jsonToString(llvm::json::Value(dataItemRows(S))));
}

const char *neverd_items_range_json(neverd_session_t Sess, neverd_va_t Begin,
                                    neverd_va_t End) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  llvm::json::Array Rows;
  if (Begin < End) {
    // The item before Begin reaches into the span where it ends past Begin.
    auto It = S->DataItems.upper_bound(Begin);
    if (It != S->DataItems.begin() &&
        std::prev(It)->second.Size > Begin - std::prev(It)->first)
      --It;
    for (; It != S->DataItems.end() && It->first < End; ++It)
      Rows.push_back(dataItemRow(It->first, It->second));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Rows))));
}

int neverd_items_save(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  ProjectWriteLock Lock(S->FilePath, S->projectNamespaceSuffix());
  if (!Lock) {
    S->setError("project writer unavailable: " + Lock.error());
    return -1;
  }
  return saveSidecar(S, itemsPath(S), dataItemRows(S), "data items") ? 0 : -1;
}

int neverd_items_load(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  const auto Path = itemsPath(S);
  std::error_code EC;
  const bool Exists = std::filesystem::exists(Path, EC);
  if (EC) {
    S->setError("cannot inspect data items: " + EC.message());
    return -1;
  }
  std::map<va_t, Session::DataItem> Items;
  if (Exists) {
    std::ifstream In(Path);
    if (!In.is_open()) {
      S->setError("cannot read data items");
      return -1;
    }
    const std::string Content = readSidecarText(In);
    auto Parsed = llvm::json::parse(Content);
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      S->setError("data items sidecar is not valid JSON");
      return -1;
    }
    const auto *Rows = Parsed->getAsArray();
    if (!Rows) {
      S->setError("data items sidecar is not an array");
      return -1;
    }
    for (const auto &Value : *Rows) {
      const auto *Row = Value.getAsObject();
      const llvm::json::Value *Address = Row ? Row->get("addr") : nullptr;
      const auto Addr =
          Address ? parsePersistedAddress(*Address) : std::optional<va_t>();
      std::string Error;
      auto Item = Addr ? parseDataItem(*S, *Addr, *Row, Error) : std::nullopt;
      if (!Item || overlappingItem(Items, *Addr, Item->Size, InvalidVA)) {
        S->setError("data items sidecar has an invalid row" +
                    (Error.empty() ? std::string() : ": " + Error));
        return -1;
      }
      Items[*Addr] = std::move(*Item);
    }
  }
  S->DataItems = std::move(Items);
  return 0;
}

// ===--------------------------------------------------------------------===//
// Load options
// ===--------------------------------------------------------------------===//

namespace {

/// The loader name that reads a file as its header or contents say, and
/// the platform name that reads a binary file's platform from its code.
constexpr llvm::StringLiteral AutomaticLoaderName("auto");
/// Who chose a binary file's platform: detection, or the user.
constexpr llvm::StringLiteral DetectedPlatformSource("detected");
constexpr llvm::StringLiteral ChosenPlatformSource("user");

std::filesystem::path loadOptionsPath(const std::filesystem::path &Input) {
  return project_files::path(Input, project_files::File::Load);
}

llvm::Error loadOptionsError(const llvm::Twine &Message) {
  return llvm::make_error<llvm::StringError>(Message,
                                             llvm::inconvertibleErrorCode());
}

/// A number of the load options: an integer, or hexadecimal digits with or
/// without 0x. Apply the same syntax to a single address and to each list item.
std::optional<uint64_t> optionNumber(const llvm::json::Value &Value) {
  if (auto Integer = Value.getAsUINT64())
    return *Integer;
  if (auto Text = Value.getAsString()) {
    llvm::StringRef Digits = *Text;
    if (!Digits.consume_front("0x"))
      Digits.consume_front("0X");
    uint64_t Result = 0;
    if (!Digits.empty() && !Digits.getAsInteger(16, Result))
      return Result;
  }
  return std::nullopt;
}

std::optional<uint64_t> optionNumber(const llvm::json::Object &Object,
                                     llvm::StringRef Key, uint64_t Missing) {
  if (const auto *Value = Object.get(Key))
    return optionNumber(*Value);
  return Missing;
}

} // namespace

llvm::Expected<LoaderChoice>
neverd::sdk::parseLoadOptions(llvm::StringRef Text) {
  auto Parsed = llvm::json::parse(Text);
  if (!Parsed)
    return Parsed.takeError();
  const auto *Object = Parsed->getAsObject();
  if (!Object)
    return loadOptionsError("load options are not a JSON object");
  const auto Loader = Object->getString("loader");
  LoaderChoice Choice;
  if ((Object->get("vectors") || Object->get("additional_entries")) &&
      Loader != getLoadRowLoader(LoadRow::Binary))
    return loadOptionsError(
        "vectors and additional entries require the binary loader");
  if (Loader == "plugin" || Object->get("plugin")) {
    const auto Plugin = Object->getString("plugin");
    const auto Processor = Object->getString("processor");
    if (Loader != "plugin" || !Plugin || Plugin->empty() ||
        Plugin->contains('\0') || !Processor || Processor->empty() ||
        Processor->contains('\0'))
      return loadOptionsError(
          "a plugin loader needs a plugin and processor ID");
    for (const auto &[Key, Value] : *Object)
      if (Key != "loader" && Key != "plugin" && Key != "processor" &&
          Key != "offset" && Key != "entry")
        return loadOptionsError("unexpected processor load option: " +
                                Key.str());
    const auto Offset = optionNumber(*Object, "offset", 0);
    if (Object->get("entry"))
      Choice.Raw.Entry = optionNumber(*Object, "entry", 0);
    if (!Offset || (Object->get("entry") && !Choice.Raw.Entry))
      return loadOptionsError("offset and entry must be unsigned addresses");
    Choice.Raw.Offset = *Offset;
    Choice.ProcessorPlugin = Plugin->str();
    Choice.Processor = Processor->str();
    return Choice;
  }
  // The slice of a universal Mach-O file, which the file's own loader reads.
  if (const auto *Field = Object->get(macho_loader::kSliceKey)) {
    const auto Slice = Field->getAsString();
    if (!Slice || Slice->empty() || Slice->contains('\0') ||
        (Loader && *Loader != AutomaticLoaderName))
      return loadOptionsError("macho_slice names a slice of a universal "
                              "Mach-O file, read by its own loader");
    Choice.MachOSlice = Slice->str();
  }
  // The member of a static library, or the image of a Mach-O file set,
  // which its own format's loader reads.
  if (const auto *Field = Object->get(archive::kMemberKey)) {
    const auto Member = archive::parseMemberChoice(*Field);
    if (!Member || !Choice.MachOSlice.empty() ||
        (Loader && *Loader != AutomaticLoaderName))
      return loadOptionsError("archive_member names a member of a static "
                              "library by its name, id or position, or an "
                              "image of a Mach-O file set by its id or "
                              "position, read by its own format's loader");
    Choice.ArchiveMember = *Member;
  }
  // The x64 view of a hybrid PE image, which its own loader reads.
  if (const auto *Field = Object->get(coff_loader::kHybridViewKey)) {
    const auto View = Field->getAsString();
    if (!View || *View != coff_loader::kHybridX64View ||
        !Choice.MachOSlice.empty() || !Choice.ArchiveMember.empty() ||
        (Loader && *Loader != AutomaticLoaderName))
      return loadOptionsError("hybrid_view names the x64 view of a hybrid PE "
                              "image, read by its own loader");
    Choice.HybridView = View->str();
  }
  using namespace macho_loader::cache_load;
  if (Object->get(kImageKey) || Loader == kLoader) {
    const auto Image = Object->getString(kImageKey);
    if (Object->get("arm_function_modes") || !Choice.MachOSlice.empty() ||
        !Choice.ArchiveMember.empty() || (Object->get(kLoaderKey) && !Loader) ||
        !Image || Image->empty() || Image->contains('\0') ||
        (Loader && *Loader != AutomaticLoaderName && *Loader != kLoader))
      return loadOptionsError(kChoiceInvalid);
    Choice.Format = BinaryFormat::MachO;
    Choice.MachOSharedCacheImage = Image->str();
    return Choice;
  }
  if (const auto *Field = Object->get("arm_function_modes")) {
    const auto *Modes = Field->getAsObject();
    if (!Modes || (Loader && *Loader != AutomaticLoaderName))
      return loadOptionsError("arm_function_modes requires a native image and "
                              "a map of function addresses to arm or thumb");
    for (const auto &[Key, Value] : *Modes) {
      const auto Entry = parsePersistedAddress(llvm::json::Value(Key.str()));
      const auto Mode = Value.getAsString();
      if (!Entry || !Mode || (*Mode != "arm" && *Mode != "thumb") ||
          !Choice.ARMFunctionModes
               .emplace(*Entry, *Mode == "arm" ? InstructionMode::ARM
                                               : InstructionMode::Thumb)
               .second)
        return loadOptionsError(
            "expected one ARM or Thumb mode per hexadecimal function address");
    }
  }
  if (!Loader || *Loader == AutomaticLoaderName)
    return Choice;
  if (*Loader == getLoadRowLoader(LoadRow::EVM)) {
    Choice.Format = BinaryFormat::EVM;
    return Choice;
  }
  if (*Loader != getLoadRowLoader(LoadRow::Binary))
    return loadOptionsError(llvm::formatv(kUnknownLoader, *Loader));
  Choice.Format = BinaryFormat::Raw;
  RawLoadOptions &Options = Choice.Raw;
  // No processor, or auto, has the load read it from the bytes.
  const llvm::StringRef Named =
      Object->getString("processor").value_or(AutomaticLoaderName);
  if (!Named.empty() && Named != AutomaticLoaderName) {
    const auto Processor = parseRawProcessor(Named);
    if (!Processor)
      return loadOptionsError(kRawProcessorHelp);
    std::tie(Options.TheArch, Options.Mode) = *Processor;
    Options.ProcessorDetected =
        Object->getString("processor_source") == DetectedPlatformSource;
    Options.ProcessorEvidence =
        Object->getString("processor_evidence").value_or("").str();
  }
  if (const auto *Field = Object->get("vectors")) {
    const auto Vectors = Field->getAsBoolean();
    if (!Vectors)
      return loadOptionsError("vectors must be a boolean");
    Options.Vectors = *Vectors;
  }
  if (const auto *Field = Object->get("additional_entries")) {
    const auto *Entries = Field->getAsArray();
    if (!Entries)
      return loadOptionsError("additional_entries must be an array");
    for (const auto &Item : *Entries) {
      const auto Address = optionNumber(Item);
      if (!Address)
        return loadOptionsError("expected an unsigned entry address");
      Options.AdditionalEntries.push_back(*Address);
    }
  }
  const auto Base = optionNumber(*Object, "base", 0);
  const auto Offset = optionNumber(*Object, "offset", 0);
  const auto Size = optionNumber(*Object, "size", 0);
  if (!Base || !Offset || !Size)
    return loadOptionsError("base, offset and size are numbers");
  Options.Base = *Base;
  Options.Offset = *Offset;
  Options.Size = *Size;
  if (Object->get("entry")) {
    const auto Entry = optionNumber(*Object, "entry", 0);
    if (!Entry)
      return loadOptionsError("entry is a number");
    Options.Entry = *Entry;
  }
  // The platform whose conventions the code follows; auto reads it from the
  // code when the file loads.
  if (const auto Platform = Object->getString("platform");
      Platform && *Platform != AutomaticLoaderName) {
    Options.Platform = parseRawPlatform(*Platform);
    if (!Options.Platform)
      return loadOptionsError("platform is auto, sysv, windows or darwin");
    Options.PlatformDetected =
        Object->getString("platform_source") == DetectedPlatformSource;
    Options.PlatformEvidence =
        Object->getString("platform_evidence").value_or("").str();
  }
  if (auto Error = Options.validateProcessorOptions())
    return std::move(Error);
  return Choice;
}

std::string neverd::sdk::loadOptionsJson(const LoaderChoice &Choice) {
  llvm::json::Object Object;
  if (!Choice.ProcessorPlugin.empty()) {
    Object["loader"] = "plugin";
    Object["plugin"] = Choice.ProcessorPlugin;
    Object["processor"] = Choice.Processor;
    Object["offset"] = vaHex(Choice.Raw.Offset);
    if (Choice.Raw.Entry)
      Object["entry"] = vaHex(*Choice.Raw.Entry);
    return jsonToString(llvm::json::Value(std::move(Object)));
  }
  if (!Choice.MachOSharedCacheImage.empty()) {
    Object[macho_loader::cache_load::kLoaderKey] =
        macho_loader::cache_load::kLoader;
    Object[macho_loader::cache_load::kImageKey] = Choice.MachOSharedCacheImage;
    return jsonToString(llvm::json::Value(std::move(Object)));
  }
  if (!Choice.MachOSlice.empty())
    Object[macho_loader::kSliceKey] = Choice.MachOSlice;
  if (!Choice.ArchiveMember.empty())
    Object[archive::kMemberKey] =
        archive::memberChoiceJSON(Choice.ArchiveMember);
  if (!Choice.HybridView.empty())
    Object[coff_loader::kHybridViewKey] = Choice.HybridView;
  if (!Choice.ARMFunctionModes.empty()) {
    llvm::json::Object Modes;
    for (const auto &[Entry, Mode] : Choice.ARMFunctionModes)
      Modes[vaHex(Entry)] = Mode == InstructionMode::ARM ? "arm" : "thumb";
    Object["arm_function_modes"] = std::move(Modes);
  }
  switch (Choice.Format) {
  case BinaryFormat::EVM:
    Object["loader"] = getLoadRowLoader(LoadRow::EVM);
    break;
  case BinaryFormat::Raw: {
    const RawLoadOptions &Raw = Choice.Raw;
    Object["loader"] = getLoadRowLoader(LoadRow::Binary);
    if (Raw.TheArch == Arch::Unknown) {
      Object["processor"] = AutomaticLoaderName;
    } else {
      Object["processor"] = getRawProcessorName(Raw.TheArch, Raw.Mode);
      Object["processor_source"] =
          Raw.ProcessorDetected ? DetectedPlatformSource : ChosenPlatformSource;
      if (!Raw.ProcessorEvidence.empty())
        Object["processor_evidence"] = Raw.ProcessorEvidence;
    }
    Object["base"] = vaHex(Raw.Base);
    Object["offset"] = vaHex(Raw.Offset);
    Object["size"] = vaHex(Raw.Size);
    if (Raw.Entry)
      Object["entry"] = vaHex(*Raw.Entry);
    if (Raw.Vectors)
      Object["vectors"] = true;
    if (!Raw.AdditionalEntries.empty()) {
      llvm::json::Array Entries;
      for (const auto Address : Raw.AdditionalEntries)
        Entries.push_back(vaHex(Address));
      Object["additional_entries"] = std::move(Entries);
    }
    if (Raw.Platform) {
      Object["platform"] = getRawPlatformName(*Raw.Platform);
      Object["platform_source"] =
          Raw.PlatformDetected ? DetectedPlatformSource : ChosenPlatformSource;
      if (!Raw.PlatformEvidence.empty())
        Object["platform_evidence"] = Raw.PlatformEvidence;
    } else {
      Object["platform"] = AutomaticLoaderName;
    }
    break;
  }
  default:
    Object["loader"] = AutomaticLoaderName;
    break;
  }
  return jsonToString(llvm::json::Value(std::move(Object)));
}

llvm::Expected<LoaderChoice>
neverd::sdk::readLoadOptionsSidecar(const std::filesystem::path &Input) {
  const auto Path = loadOptionsPath(Input);
  std::error_code EC;
  if (!std::filesystem::exists(Path, EC))
    return LoaderChoice();
  auto Buffer = llvm::MemoryBuffer::getFile(pathToUTF8(Path));
  if (!Buffer)
    return loadOptionsError("cannot read the load options sidecar");
  auto Options = parseLoadOptions((*Buffer)->getBuffer());
  if (!Options)
    return loadOptionsError("load options sidecar: " +
                            llvm::toString(Options.takeError()));
  return Options;
}

llvm::Expected<LoaderChoice>
neverd::sdk::sessionLoadOptions(const Session *S,
                                const std::filesystem::path &Input) {
  if (S && S->RequestedLoad)
    return *S->RequestedLoad;
  if (S && S->Loaded &&
      (S->Processor || S->Img.MachOSharedCache ||
       !S->Img.MachOUniversalSlice.empty() || !S->Img.ArchiveMember.empty())) {
    // Reanalysis must retain this session's image even if another window
    // saved a different selection in the input's root load-options file.
    std::error_code Error;
    if (Input == S->FilePath ||
        std::filesystem::equivalent(Input, S->SanitizeSourcePath, Error))
      return S->LoadedChoice;
  }
  return readLoadOptionsSidecar(Input);
}

llvm::Error
neverd::sdk::settleBinaryFileProcessor(const std::filesystem::path &Input,
                                       LoaderChoice &Choice) {
  RawLoadOptions &Raw = Choice.Raw;
  if (Choice.Format != BinaryFormat::Raw || Raw.TheArch != Arch::Unknown)
    return llvm::Error::success();
  auto Buffer = llvm::MemoryBuffer::getFile(pathToUTF8(Input),
                                            /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer)
    return loadOptionsError("cannot read the binary file");
  // The bytes the load reads.
  llvm::ArrayRef<uint8_t> Bytes =
      llvm::arrayRefFromStringRef((*Buffer)->getBuffer());
  Bytes = Bytes.drop_front(std::min<uint64_t>(Raw.Offset, Bytes.size()));
  if (Raw.Size)
    Bytes = Bytes.take_front(std::min<uint64_t>(Raw.Size, Bytes.size()));
  const ISAIdentification Found = identifyISA(Bytes);
  const llvm::StringRef Processor = Found.detectedProcessor();
  using Verdict = ISAIdentification::Verdict;
  if (Processor.empty()) {
    switch (Found.Outcome) {
    case Verdict::NoCode:
      return loadOptionsError("no part of the file looks like code of an "
                              "instruction set NeverD knows; name the "
                              "processor to read it as");
    case Verdict::Settled:
      return loadOptionsError(llvm::formatv(
          "the code looks like {0}, which NeverD cannot decode; name a "
          "processor to read it as one anyway",
          Found.Guesses.front().Name));
    case Verdict::WidthUnclear:
      return loadOptionsError(llvm::formatv(
          "the code looks like {0} or {1}, and its instructions do not tell "
          "which; name the processor to read it as",
          Found.Guesses[0].Name, Found.Guesses[1].Name));
    case Verdict::Unclear:
      return loadOptionsError(
          llvm::formatv("the bytes do not show one processor clearly ({0}); "
                        "name the processor to read it as",
                        Found.describe()));
    }
  }
  // Instructions off their alignment would decode as other instructions.
  if (!Found.Fingerprint && Found.CodeOffset)
    return loadOptionsError(llvm::formatv(
        "the code looks like {0}, whose instructions align to {1} bytes from "
        "offset {2} of the bytes read; set the file offset to {3}",
        Found.Guesses.front().Name, Found.CodeUnit, Found.CodeOffset,
        Raw.Offset + Found.CodeOffset));
  std::tie(Raw.TheArch, Raw.Mode) = *parseRawProcessor(Processor);
  Raw.ProcessorDetected = true;
  Raw.ProcessorEvidence = Found.describe();
  return llvm::Error::success();
}

void neverd::sdk::settleBinaryFilePlatform(BinaryImage &Img,
                                           LoaderChoice &Choice) {
  if (!Choice.ProcessorPlugin.empty() || Img.Format != BinaryFormat::Raw ||
      Img.ConventionFormat != BinaryFormat::Unknown)
    return;
  // The platform probe reads x86 or ARM instructions and desktop strings.
  // A raw 68000 board or cartridge supplies no C calling convention.
  if (Img.Arch == Arch::M68K)
    return;
  Decoder Dec;
  PlatformEvidence Evidence;
  if (Dec.init(Img))
    Evidence = readPlatformEvidence(Img, Dec);
  Img.ConventionFormat = Evidence.Platform;
  Choice.Raw.Platform = Evidence.Platform;
  Choice.Raw.PlatformDetected = true;
  Choice.Raw.PlatformEvidence = Evidence.describe();
}

int neverd_session_set_load_options(neverd_session_t Sess,
                                    const char *OptionsJson) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!OptionsJson) {
    S->RequestedLoad.reset();
    return 0;
  }
  auto Choice = parseLoadOptions(OptionsJson);
  if (!Choice) {
    S->setError(llvm::toString(Choice.takeError()));
    return -1;
  }
  S->RequestedLoad = *Choice;
  return 0;
}

const char *neverd_session_load_options_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return dupStr(S && S->Loaded ? loadOptionsJson(S->LoadedChoice)
                               : std::string("{}"));
}

int neverd_load_options_save(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->requireFileBacked())
    return -1;
  if (!S->Loaded)
    return -1;
  ProjectWriteLock Lock(S->FilePath);
  if (!Lock) {
    S->setError("project writer unavailable: " + Lock.error());
    return -1;
  }
  std::unique_ptr<ProjectWriteLock> ImageLock;
  if (!S->projectNamespaceSuffix().empty()) {
    // Saving the root selection also records this image's input identity,
    // a cache image's or a slice's of its own.  Both writers must be owned
    // before publishing either project file.
    ImageLock = std::make_unique<ProjectWriteLock>(S->FilePath,
                                                   S->projectNamespaceSuffix());
    if (!*ImageLock) {
      S->setError(
          std::string(macho_loader::cache_load::kProjectWriterUnavailable) +
          ImageLock->error());
      return -1;
    }
    if (auto Error = project_files::prepare(S->FilePath)) {
      S->setError(Error.message());
      return -1;
    }
  }
  const auto Path = loadOptionsPath(S->FilePath);
  // A file read as its header or contents say needs no sidecar.
  if (S->LoadedChoice.Format == BinaryFormat::Unknown &&
      S->LoadedChoice.ProcessorPlugin.empty() &&
      S->LoadedChoice.ARMFunctionModes.empty() &&
      S->LoadedChoice.MachOSlice.empty() &&
      S->LoadedChoice.ArchiveMember.empty()) {
    std::error_code EC;
    std::filesystem::remove(Path, EC);
    if (EC) {
      S->setError("cannot remove the load options sidecar: " + EC.message());
      return -1;
    }
    return 0;
  }
  auto Value = llvm::json::parse(loadOptionsJson(S->LoadedChoice));
  if (!Value) {
    S->setError(llvm::toString(Value.takeError()));
    return -1;
  }
  return saveSidecar(S, Path, std::move(*Value), "load options") ? 0 : -1;
}

//===- ArtifactInspection.cpp - Domain object reader adapters ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Project existing offline inventories into shared tables and coordinates.
//
//===----------------------------------------------------------------------===//

#include "ArtifactInspection.h"

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/analysis/JVMRecovery.h"
#include "neverd/analysis/LuaRecovery.h"
#include "neverd/analysis/PythonRecovery.h"
#include "neverd/dalvik/Model.h"
#include "neverd/model/Artifact.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/NumericInput.h"
#include "neverd/support/SHA256.h"
#include "neverd/web/Error.h"
#include "neverd/web/SeekableZip.h"
#ifdef NEVERD_ENABLE_WEB_ANALYSIS
#include "TauriInitializer.h"

#include "neverd/web/DataPack.h"
#include "neverd/web/Nexe.h"
#include "neverd/web/Pkg.h"
#include "neverd/web/SEA.h"
#include "neverd/web/Session.h"
#include "neverd/web/Wails.h"
#endif

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <fstream>

using namespace llvm;
using namespace neverd::object;

namespace neverd::sdk {
namespace {

enum class Family { Model, Web, JVM, Python, Lua, Android, IOS };

std::optional<Family> family(const std::filesystem::path &Path,
                             const json::Object &Request) {
  if (auto Explicit = Request.getString("input_kind")) {
    if (*Explicit == "model")
      return Family::Model;
    if (*Explicit == "web")
      return Family::Web;
    if (*Explicit == "jvm")
      return Family::JVM;
    if (*Explicit == "python")
      return Family::Python;
    if (*Explicit == "lua")
      return Family::Lua;
    if (*Explicit == "android")
      return Family::Android;
    if (*Explicit == "ios")
      return Family::IOS;
    return std::nullopt;
  }
  const auto Filename = StringRef(pathToUTF8(Path.filename())).lower();
  const auto Extension = StringRef(pathToUTF8(Path.extension())).lower();
  if (llvm::is_contained({".gguf", ".safetensors", ".onnx", ".pt", ".pth",
                          ".ckpt", ".pkl", ".pickle"},
                         Extension) ||
      StringRef(Filename).ends_with(".safetensors.index.json"))
    return Family::Model;
  if (llvm::is_contained({".js", ".mjs", ".cjs", ".jsx", ".ts", ".tsx", ".html",
                          ".htm", ".asar", ".zip", ".tgz", ".tar", ".map"},
                         Extension))
    return Family::Web;
  if (Extension == ".class" || Extension == ".jar" || Extension == ".java")
    return Family::JVM;
  if (Extension == ".pyc" || Extension == ".pyz" || Extension == ".py")
    return Family::Python;
  if (Extension == ".lua" || Extension == ".luac" || Extension == ".luau")
    return Family::Lua;
  if (Extension == ".apk" || Extension == ".dex" || Extension == ".smali")
    return Family::Android;
  if (Extension == ".ipa" || Extension == ".app")
    return Family::IOS;
  std::error_code EC;
  if (std::filesystem::is_directory(Path, EC))
    return std::nullopt;
  if (!std::filesystem::is_regular_file(Path, EC))
    return std::nullopt;
  std::ifstream Input(Path, std::ios::binary);
  char Header[8] = {};
  Input.read(Header, sizeof(Header));
  const StringRef Magic(Header, Input.gcount());
  if (Magic.starts_with("GGUF"))
    return Family::Model;
  if (Magic.starts_with("\x1bLua") || Magic.starts_with("\x1bLJ"))
    return Family::Lua;
  if (Magic.starts_with("dex\n"))
    return Family::Android;
  // Java's magic is also the Mach-O universal magic. Its extension or an
  // explicit kind resolves the collision without overriding a native file.
  return std::nullopt;
}

Expected<json::Object> document(StringRef Text) {
  auto Data = json::parse(Text);
  if (!Data)
    return Data.takeError();
  if (auto *Obj = Data->getAsObject())
    return std::move(*Obj);
  return createStringError(inconvertibleErrorCode(),
                           "Reader returned no artifact record");
}

std::string label(const json::Object &Obj,
                  std::initializer_list<StringRef> Keys) {
  for (auto K : Keys)
    if (const auto *Value = Obj.get(K)) {
      if (auto Text = Value->getAsString(); Text && !Text->empty())
        return Text->str();
      if (auto Number = Value->getAsInteger())
        return std::to_string(*Number);
    }
  return {};
}

std::optional<uint64_t> number(const json::Object &Obj,
                               std::initializer_list<StringRef> Keys) {
  for (auto K : Keys)
    if (const auto *V = Obj.get(K)) {
      if (auto N = V->getAsUINT64())
        return N;
      if (auto S = V->getAsString())
        if (auto N = neverd::parseUnsignedDecimalOrHex(*S))
          return N;
    }
  return std::nullopt;
}

void appendSpan(Field &Row, Coordinate Kind, std::optional<uint64_t> At,
                std::optional<uint64_t> Size, StringRef Source = {}) {
  if (At && Size && *Size && *Size - 1 <= UINT64_MAX - *At)
    Row.Target.push_back({Kind, *At, *Size, Source.str()});
}

void diagnostics(Report &Out, const json::Object &Doc, StringRef Key) {
  if (const auto *Rows = Doc.getArray(Key))
    for (const auto &Value : *Rows)
      if (const auto *Row = Value.getAsObject())
        Out.diagnostic(label(*Row, {"code", "rule", "reason"}),
                       label(*Row, {"message", "reason"}));
}

json::Object readerFailure(Error Err) {
  return failure("artifact_reader_error", toString(std::move(Err)));
}

void baseSummary(Report &Out, const std::filesystem::path &Path, StringRef Kind,
                 StringRef Profile, StringRef FileKind) {
  Out.Summary["format"] = Kind.str();
  Out.Summary["profile"] = Profile.str();
  Out.Summary["file_kind"] = FileKind.str();
  std::error_code EC;
  const auto Size = std::filesystem::file_size(Path, EC);
  if (!EC)
    Out.Summary["file_size"] = hex(Size);
  else
    Out.Summary["file_size"] = nullptr;
}

json::Object editModel(const std::filesystem::path &Path,
                       const json::Object &Request, StopProbe Stop) {
  const auto Action = Request.getString("action").value_or("");
  const auto Input = pathToUTF8(Path);
  const auto *Plan = Request.getObject("plan");
  const auto Extension = StringRef(pathToUTF8(Path.extension())).lower();
  if (Extension != ".gguf") {
    std::ifstream File(Path, std::ios::binary);
    char Magic[4];
    if (!File.read(Magic, sizeof(Magic)) ||
        StringRef(Magic, sizeof(Magic)) != "GGUF")
      return failure("read_only",
                     "Structured model output requires a standalone GGUF");
  }
  std::string Digest, Settings, Destination;
  if (Action != "prepare") {
    if (!Plan || Plan->getInteger("schema_version") != 1 ||
        Plan->getString("format") != "model" ||
        Plan->getString("profile") != "gguf")
      return failure("invalid_plan", "Expected a standalone GGUF plan v1");
    Digest = label(*Plan, {"sha256"});
    if (Digest.size() != 64)
      return failure("invalid_plan",
                     "A GGUF plan requires its original SHA-256");
    const auto Mode = Plan->getString("mode");
    if (Mode == "gguf_reconstruction") {
      const auto *Policy = Plan->getObject("policy");
      if (!Policy)
        return failure("invalid_plan",
                       "Explicit GGUF reconstruction requires a policy");
      Settings = formatv("{0}", json::Value(json::Object(*Policy))).str();
    } else if (Mode != "byte_preserving" || !Plan->getArray("operations") ||
               !Plan->getArray("operations")->empty()) {
      return failure("read_only", "Only empty GGUF copy plans or explicit "
                                  "template reconstruction are supported");
    }
    if (Action == "apply") {
      Destination = label(Request, {"output"});
      if (Destination.empty() || StringRef(Destination).contains('\0'))
        return failure("invalid_request",
                       "Applying a plan requires a new output path");
    }
  }
  auto Report = document(model::planGGUF(
      Input.c_str(), Destination.empty() ? nullptr : Destination.c_str(),
      Settings.empty() ? nullptr : Settings.c_str(),
      Digest.empty() ? nullptr : Digest.c_str(),
      [&] { return Stop && Stop(); }));
  if (!Report)
    return readerFailure(Report.takeError());
  const auto State = Report->getString("status");
  if (State == "cancelled")
    return failure("cancelled", "GGUF operation cancelled");
  if (State != "verified" && State != "previewed") {
    const auto Message =
        Report->getString("error").value_or("GGUF plan refused");
    const auto Code = Message.contains("digest changed") ? "stale_plan"
                      : Message.contains("standalone")
                          ? "read_only"
                          : "artifact_reader_error";
    return failure(Code, Message);
  }
  if (Action == "prepare")
    return json::Object{
        {"schema_version", 1},
        {"status", "ok"},
        {"plan", json::Object{{"schema_version", 1},
                              {"format", "model"},
                              {"profile", "gguf"},
                              {"mode", "byte_preserving"},
                              {"sha256", *Report->get("input_sha256")},
                              {"operations", json::Array{}}}}};
  json::Array Changes;
  if (const auto *Fields = Report->getArray("changed_fields"))
    for (const auto &Value : *Fields) {
      const auto &F = *Value.getAsObject();
      json::Object Change{{"field", label(F, {"field"})}};
      const auto In = number(F, {"input_offset"});
      const auto OldSize = number(F, {"input_length", "length"});
      const auto Out = number(F, {"output_offset"});
      const auto NewSize = number(F, {"output_length", "length"});
      if (In && OldSize)
        Change["range"] = spanJSON({Coordinate::File, *In, *OldSize});
      if (Out && NewSize)
        Change["output_range"] = spanJSON({Coordinate::File, *Out, *NewSize});
      Changes.push_back(std::move(Change));
    }
  return json::Object{{"schema_version", 1},
                      {"status", "ok"},
                      {"published", State == "verified"},
                      {"input_sha256", *Report->get("input_sha256")},
                      {"changes", std::move(Changes)},
                      {"signature_impact", "not_applicable"},
                      {"audit", std::move(*Report)}};
}

json::Object inspectModel(const std::filesystem::path &Path,
                          const json::Object &Request, const Query &Filter,
                          StopProbe Stop) {
  // Page the tensor inventory in its owning reader. Whole-table sort and range
  // queries visit the remaining pages without reading the tensor payloads.
  model::Options O;
  O.Cancel = [&] { return Stop && Stop(); };
  O.GapBytes = 0;
  O.ExternalData = true;
  const bool Tensors = Filter.Table == "tensors";
  const bool Graphs = Filter.Table == "graphs";
  const bool Paged = Tensors || Graphs;
  const bool Direct = Paged && Filter.Sort.empty() && !Filter.Range &&
                      Filter.FieldID.empty() && Filter.Search.empty();
  if (Direct) {
    O.Offset = Tensors ? Filter.Offset : 0;
    O.GraphOffset = Graphs ? Filter.Offset : 0;
  }
  O.Limit = Paged ? (Direct ? Filter.Limit : model::limits::kMaxPage) : 1;
  if (auto Scope = Request.getString("graph"))
    O.GraphScope = Scope->str();
  auto Initial = document(model::scan(Path, O));
  if (!Initial)
    return readerFailure(Initial.takeError());
  if (Initial->getString("status") == "cancelled")
    return failure("cancelled", "Model inspection cancelled");
  const auto *Packages = Initial->getArray("packages");
  if (!Packages || Packages->empty())
    return failure(
        "artifact_reader_error",
        Initial->getString("error").value_or("No admitted model package"));

  auto Page = Filter;
  if (Direct)
    Page.Offset = 0;
  Report Out("", Page, Stop);
  baseSummary(Out, Path, "model", "model-scan-v1", "model");
  Out.tables({{"packages", "Packages"},
              {"members", "Members"},
              {"metadata", "Metadata"},
              {"tensors", "Tensors"},
              {"graphs", "ONNX Graphs"},
              {"findings", "Findings"}});
  const auto Wanted = Request.getString("member");
  const auto findPackage =
      [Wanted](const json::Array &List) -> const json::Object * {
    for (const auto &Entry : List)
      if (const auto *P = Entry.getAsObject();
          P && (!Wanted || P->getString("id") == Wanted))
        return P;
    return nullptr;
  };
  const auto *Package = findPackage(*Packages);
  if (!Package)
    return failure("invalid_selection", "Unknown model package");
  Out.Summary["package"] = *Package->get("id");
  Out.Summary["tensor_payload_bytes_read"] =
      *Package->get("tensor_payload_bytes_read");
  const auto RootFile = pathToUTF8(Path.filename());
  const auto addRows = [&](const json::Object &Data, StringRef Key) {
    const auto *List = Data.getArray(Key);
    if (!List)
      return;
    size_t I = 0;
    for (const auto &Record : *List) {
      if (Out.stopped())
        return;
      const auto *Item = Record.getAsObject();
      if (!Item)
        continue;
      auto Name = label(*Item, {"name", "key", "id", "path", "source", "rule"});
      const auto Member = label(*Item, {"artifact", "file", "source"});
      const auto ID = "model." + Key.str() + "." + label(Data, {"id"}) + "." +
                      (!Name.empty() ? Name : std::to_string(O.Offset + I));
      Field Row{ID, Name, label(*Item, {"type", "kind", "size", "dtype"}), ""};
      Row.Evidence = *Item;
      const auto At = number(*Item, {"offset", "byte_offset"});
      auto Size = number(*Item, {"storage_bytes", "length", "byte_length"});
      if (!Size && (Key == "graphs" || Key == "metadata")) {
        if (const auto End = number(*Item, {"end"}); End && At && *End >= *At)
          Size = *End - *At;
      }
      if (At && Size) {
        const auto Source = Member == RootFile ? std::string() : Member;
        appendSpan(Row, Coordinate::File, At, Size, Source);
      }
      Out.add(std::move(Row));
      ++I;
    }
  };

  if (Out.wants("packages")) {
    for (const auto &V : *Packages) {
      const auto &P = *V.getAsObject();
      auto Name = label(P, {"id"});
      Field Row{"model.package." + Name, Name, label(P, {"tensor_count"}),
                "Number of tensors in this package"};
      Out.add(std::move(Row));
    }
  } else if (Out.wants("members") || Out.wants("metadata") ||
             Out.wants("graphs") || Out.wants("findings") || Tensors) {
    addRows(*Package, Filter.Table);
  }
  diagnostics(Out, *Package, "coverage_gaps");
  if (const auto *Gaps = Package->getArray("coverage_gaps")) {
    for (const auto &Value : *Gaps) {
      const auto *Gap = Value.getAsObject();
      const auto *Evidence = Gap ? Gap->getObject("evidence") : nullptr;
      const auto *Missing =
          Evidence ? Evidence->getArray("missing_parts") : nullptr;
      if (!Missing)
        continue;
      Out.Summary["missing_parts"] = json::Array(*Missing);
      if (!Out.wants("members"))
        continue;
      for (const auto &Record : *Missing) {
        const auto &Range = *Record.getAsObject();
        const auto ID = label(Range, {"first_index"});
        const auto First = label(Range, {"first_member", "first_index"});
        const auto Last = label(Range, {"last_member", "last_index"});
        Field Row{"model.missing." + ID, First, First == Last ? "" : Last,
                  "Declared GGUF shard or shard range is missing"};
        Row.Status = "absent";
        Row.Evidence = Range;
        Out.add(std::move(Row));
      }
    }
  }
  if (Paged) {
    const auto Total = number(*Package, {Tensors ? "matching_tensor_count"
                                                 : "matching_graph_count"})
                           .value_or(0);
    if (Direct) {
      Out.pageTotal(Total);
    } else {
      const auto Expected = Package->getString("snapshot_id");
      auto &Cursor = Tensors ? O.Offset : O.GraphOffset;
      for (Cursor = O.Limit; Cursor < Total && !Out.stopped();
           Cursor += O.Limit) {
        auto Extra = document(model::scan(Path, O));
        if (!Extra)
          return readerFailure(Extra.takeError());
        const auto *List = Extra->getArray("packages");
        const auto *Next = List ? findPackage(*List) : nullptr;
        if (!Out.stopped() &&
            (!Next || Next->getString("snapshot_id") != Expected))
          return failure("stale_input",
                         "Model package changed while building the table");
        if (Next)
          addRows(*Next, Filter.Table);
      }
    }
  }
  auto Result = Out.finish();
  if (Direct && Result.getString("status") == "ok")
    Result["offset"] = Filter.Offset;
  return Result;
}

json::Object inspectManaged(Family Kind, const std::filesystem::path &Path,
                            const json::Object &Request, const Query &Filter,
                            StopProbe Stop) {
  const auto Cancelled = [&] { return Stop && Stop(); };
  const auto Filename = pathToUTF8(Path);
  const auto Profile = Request.getString("profile").value_or("auto");
  const bool Extract = Request.getString("action") == "extract";
  StringRef Format;
  json::Object Source;
  if (Kind == Family::JVM) {
    Format = "jvm";
    json::Object Options{{"inventory", true}};
    if (const auto Release = Request.getInteger("release"))
      Options["release"] = *Release;
    if (const auto Member = Request.getInteger("member"))
      Options["component"] = *Member;
    auto Parsed = document(jvm::recoverFileJSON(
        Filename, formatv("{0}", json::Value(std::move(Options))).str(),
        Cancelled));
    if (!Parsed)
      return readerFailure(Parsed.takeError());
    Source = std::move(*Parsed);
  } else if (Kind == Family::Python) {
    Format = "python";
    Source = python::recoverFile(Filename, Profile, Cancelled,
                                 Request.getInteger("member").value_or(-1));
  } else {
    Format = "lua";
    Source = lua::recoverFile(Filename, Profile, Cancelled);
  }
  if (Cancelled() || Source.getString("status") == "cancelled")
    return failure("cancelled", "Artifact inventory cancelled");
  const auto State = Source.getString("status").value_or("");
  if (State == "malformed" || State == "unsupported" ||
      State == "budget_exceeded") {
    StringRef Message = "Artifact reader refused input";
    if (const auto *D = Source.getArray("diagnostics"); D && !D->empty())
      Message =
          D->front().getAsObject()->getString("message").value_or(Message);
    return failure(State, Message);
  }
  if (Extract) {
    const auto Output = Request.getString("output").value_or("");
    const auto *Functions = Source.getArray("functions");
    if (!Functions)
      return failure("read_only",
                     "The selected artifact has no admitted source export");
    const auto Selection = Request.getInteger("member").value_or(0);
    const auto Found =
        llvm::find_if(*Functions, [Selection](const json::Value &V) {
          const auto &Item = *V.getAsObject();
          return Item.getInteger("id") == Selection &&
                 Item.getString("status") == "extracted_source" &&
                 Item.getString("source").has_value();
        });
    if (Found == Functions->end())
      return failure("read_only", "Choose an admitted original source record");
    return publishExtracted(*Found->getAsObject()->getString("source"), Output,
                            Stop);
  }
  Report Out("", Filter, Stop);
  const auto SelectedProfile = Source.getString("profile").value_or(Profile);
  baseSummary(Out, Path, Format, SelectedProfile, "bytecode");
  if (Source.getObject("evidence"))
    Out.Summary["reader_evidence"] = *Source.get("evidence");
  Out.tables({{"members", "Components"}, {"code", "Code Ranges"}});
  diagnostics(Out, Source, "diagnostics");
  if (const auto *Components = Source.getArray("components")) {
    for (const auto &Record : *Components) {
      if (Out.stopped())
        break;
      const auto &Item = *Record.getAsObject();
      const auto ID = label(Item, {"id"});
      const auto Type = label(Item, {"kind"});
      const auto Name = label(Item, {"name", "path", "id"});
      if (Out.wants("members")) {
        Field Row{Format.str() + ".member." + ID, Name, Type,
                  label(Item, {"backend"})};
        Row.Status = label(Item, {"status"});
        if (const auto *Inventory = Item.getObject("inventory"))
          Row.Evidence = *Inventory;
        else
          Row.Evidence = Item;
        appendSpan(Row, Coordinate::File,
                   number(Item, {"stored_offset", "data_file_offset"}),
                   number(Item, {"stored_bytes", "bytes"}));
        Out.add(std::move(Row));
      }
      if (Out.wants("code")) {
        const auto *Methods = Item.getArray("methods");
        if (!Methods)
          continue;
        for (const auto &Value : *Methods) {
          const auto &Method = *Value.getAsObject();
          Field Row{Format.str() + ".method." + ID + "." +
                        label(Method, {"id", "index"}),
                    label(Method, {"name"}), label(Method, {"descriptor"}),
                    Name};
          const auto Relative = number(Method, {"code_offset"});
          const auto Size = number(Method, {"code_bytes"});
          appendSpan(
              Row, Item.get("parent") ? Coordinate::Decoded : Coordinate::File,
              Relative, Size, Item.get("parent") ? StringRef(ID) : StringRef());
          Out.add(std::move(Row));
        }
      }
    }
  }
  if (Out.wants("members") && Kind == Family::Lua) {
    Field Row{"lua.input", pathToUTF8(Path.filename()), SelectedProfile.str(),
              "Standalone Lua chunk or source"};
    appendSpan(Row, Coordinate::File, 0, number(Source, {"input_bytes"}));
    Out.add(std::move(Row));
  }
  if (Out.wants("code"))
    if (const auto *Functions = Source.getArray("functions"))
      for (const auto &V : *Functions) {
        if (Out.stopped())
          break;
        const auto &F = *V.getAsObject();
        const auto ID = label(F, {"id"});
        const auto Component = number(F, {"component"});
        Field Row{Format.str() + ".code." + ID, label(F, {"name", "id"}),
                  label(F, {"status"}), "Code object or prototype"};
        const auto Start = number(F, {"offset"});
        const auto End = number(F, {"end_offset"});
        const bool Primary = !Component || *Component == 0;
        if (Start && End && *End >= *Start)
          appendSpan(Row, Primary ? Coordinate::File : Coordinate::Decoded,
                     Start, *End - *Start,
                     Primary ? "" : label(F, {"component"}));
        if (F.getString("status") == "extracted_source" &&
            F.getString("source"))
          if (const auto ID = F.getInteger("id"))
            Row.Evidence["extract_member"] = *ID;
        Out.add(std::move(Row));
      }
  return Out.finish();
}

void androidRows(StringRef Bytes, std::string_view ID, StringRef Extension,
                 Report &Out, std::optional<uint64_t> FileBase = 0) {
  namespace dalvik = mobile::dalvik;
  mobile::Budget Budget;
  if (Extension == ".dex" && Bytes.starts_with("dex\n") && Bytes.size() >= 8)
    Out.Summary["bytecode_version"] = Bytes.slice(4, 7).str();
  if (Out.wants("classes") && Extension == ".dex") {
    for (const auto &Name : dalvik::listDexClasses(Bytes, Budget)) {
      if (Out.stopped())
        break;
      Out.add(Field{"android.class." + Name, Name, "", "DEX class descriptor"});
    }
    return;
  }
  std::vector<dalvik::Class> Classes;
  if (Extension == ".smali")
    Classes.push_back(dalvik::parseSmali(Bytes, ID, Budget));
  else
    Classes = dalvik::parseDex(Bytes, ID, Budget);
  for (const auto &C : Classes) {
    if (Out.stopped())
      break;
    if (Out.wants("classes")) {
      Out.add(Field{"android.class." + C.name, C.name, "",
                    "Smali class descriptor"});
      continue;
    }
    for (const auto &M : C.methods) {
      if (Out.stopped())
        return;
      Field Row{"android.method." + M.reference.identity(),
                M.reference.identity(), hex(M.code_end),
                "Code size in Dalvik code units"};
      appendSpan(Row, Coordinate::PC, 0, M.code_end, Row.ID);
      if (M.dex_code_span) {
        const auto Span = *M.dex_code_span;
        if (FileBase)
          appendSpan(Row, Coordinate::File, *FileBase + Span.Offset, Span.Size);
        else
          appendSpan(Row, Coordinate::Decoded, Span.Offset, Span.Size, ID);
      }
      Out.add(std::move(Row));
    }
  }
}

class LocalZip {
public:
  explicit LocalZip(const std::filesystem::path &Path)
      : Input(Path, std::ios::binary) {}

  std::string read(uint64_t At, uint64_t Size) {
    std::string Bytes(Size, '\0');
    Input.seekg(At);
    if (!Input.read(Bytes.data(), Size))
      throw web::Error("truncated_member_range");
    return Bytes;
  }

  std::string decode(const web::CheckpointZipMember &Member, StopProbe Stop) {
    const auto &Record = Member.Record;
    if (Record.Size > web::Limits{}.MaxMemberBytes)
      throw web::Error("member_budget_exceeded");
    std::string Bytes;
    uint64_t Steps = 0;
    web::decodeZipMemberRange(
        Record.StoredSize,
        [&](uint64_t At, uint64_t Size) {
          return read(Record.StoredOffset + At, Size);
        },
        Record.Compression, Record.Size, Member.CRC,
        [&](std::string_view Part) { Bytes.append(Part); }, Steps, Stop);
    return Bytes;
  }

  std::vector<web::CheckpointZipMember> inventory(uint64_t Size,
                                                  StopProbe Stop) {
    return web::readCheckpointZipDirectory(
        Size, [&](uint64_t At, uint64_t Count) { return read(At, Count); },
        Stop);
  }

private:
  std::ifstream Input;
};

Expected<std::filesystem::path> appMember(const std::filesystem::path &Root,
                                          StringRef Member) {
  const std::filesystem::path Relative =
      std::filesystem::path(std::u8string(Member.begin(), Member.end()));
  auto Path = Root;
  if (Member.empty() || Member.contains('\0') || Relative.has_root_path())
    return createStringError(inconvertibleErrorCode(),
                             "Expected a relative bundle member");
  for (const auto &Part : Relative) {
    if (Part == ".." || Part == ".")
      return createStringError(inconvertibleErrorCode(),
                               "Invalid bundle member path");
    Path /= Part;
    std::error_code EC;
    const auto Status = std::filesystem::symlink_status(Path, EC);
    if (EC || std::filesystem::is_symlink(Status))
      return createStringError(inconvertibleErrorCode(),
                               "Bundle member is unavailable");
  }
  std::error_code EC;
  if (!std::filesystem::is_regular_file(Path, EC))
    return createStringError(inconvertibleErrorCode(),
                             "Expected a regular bundle member");
  return Path;
}

const web::CheckpointZipMember *
uniqueMember(ArrayRef<web::CheckpointZipMember> Members, StringRef Choice) {
  const web::CheckpointZipMember *Found = nullptr;
  for (const auto &Member : Members) {
    if (Member.Record.Path != Choice && Member.Record.ID != Choice)
      continue;
    if (Found)
      return nullptr;
    Found = &Member;
  }
  return Found && Found->Record.available() ? Found : nullptr;
}

json::Object nestedNative(StringRef Bytes, StringRef Member,
                          StringRef Container, std::optional<uint64_t> Base,
                          const json::Object &Request, StopProbe Stop) {
  if (Request.get("range"))
    return failure("unsupported_range",
                   "Range filtering is unavailable for nested native tables");
  auto Options = Request;
  Options.erase("input_kind");
  Options.erase("member");
  Options.erase("profile");
  auto Report =
      inspectNativeBuffer(MemoryBufferRef(Bytes, Member), Options, Stop);
  if (Report.getString("status") != "ok")
    return Report;
  auto &Summary = *Report.getObject("summary");
  Summary["parent_container"] = Container.str();
  Summary["member"] = Member.str();
  for (auto &Value : *Report.getArray("rows")) {
    auto &Row = *Value.getAsObject();
    Row["editable"] = false;
    Row["disassembly"] = false;
    for (const auto Key : {"encoding", "target"}) {
      auto &Spans = *Row.getArray(Key);
      json::Array Physical;
      for (auto &S : Spans) {
        auto &Span = *S.getAsObject();
        if (Span.getString("kind") != "file")
          continue;
        if (Base) {
          auto Storage = Span;
          Storage["start"] = hex(*Base + *number(Span, {"start"}));
          Physical.push_back(std::move(Storage));
        }
        Span["kind"] = Base || Container == "app" ? "member" : "decoded";
        Span["source"] = Member.str();
        if (Container == "app") {
          auto Storage = Span;
          Storage["kind"] = "file";
          Physical.push_back(std::move(Storage));
        }
      }
      for (auto &Storage : Physical)
        Spans.push_back(std::move(Storage));
    }
  }
  return Report;
}

json::Object inspectMobile(Family Kind, const std::filesystem::path &Path,
                           const json::Object &Request, const Query &Filter,
                           StopProbe Stop) {
  Report Out("", Filter, Stop);
  const auto Extension = StringRef(pathToUTF8(Path.extension())).lower();
  const auto Action = Request.getString("action").value_or("inspect");
  const auto Member = Request.getString("member");
  const bool Extract = Action == "extract";
  const auto Destination = Request.getString("output").value_or("");
  const auto CheckStop = [&] { return Out.stopped(); };
  baseSummary(Out, Path, Kind == Family::Android ? "android" : "ios", Extension,
              "application");
  Out.tables({{"members", "Members"}});
  if (Kind == Family::Android)
    Out.tables({{"classes", "Classes"}, {"code", "Code Ranges"}});
  const bool Dalvik = Out.wants("classes") || Out.wants("code");
  if (Extract && !Member)
    return failure("invalid_selection", "Choose an admitted member to extract");
  if (Extension == ".app") {
    if (Member && !Out.wants("members")) {
      auto Selected = appMember(Path, *Member);
      if (!Selected)
        return failure("invalid_selection", toString(Selected.takeError()));
      auto Input = MemoryBuffer::getFile(pathToUTF8(*Selected), false, false);
      if (!Input)
        return failure("input_unavailable", Input.getError().message());
      if (Extract)
        return publishExtracted((*Input)->getBuffer(), Destination, Stop);
      return nestedNative((*Input)->getBuffer(), *Member, "app", std::nullopt,
                          Request, Stop);
    }
    if (!Out.wants("members"))
      return Out.finish();
    std::error_code EC;
    std::filesystem::recursive_directory_iterator It(Path, EC), End;
    for (; !EC && It != End && !Out.stopped(); It.increment(EC)) {
      const auto Relative = pathToUTF8(It->path().lexically_relative(Path));
      Field Row{"ios.member." + Relative, Relative, "", "App bundle member"};
      const auto Storage = It->symlink_status(EC);
      if (std::filesystem::is_regular_file(Storage)) {
        const auto Size = It->file_size(EC);
        if (!EC) {
          Row.Value = hex(Size);
          Row.Evidence["extract_member"] = Relative;
          appendSpan(Row, Coordinate::File, 0, Size, Relative);
        }
      } else {
        Row.Status =
            std::filesystem::is_symlink(Storage) ? "link" : "directory";
      }
      Out.add(std::move(Row));
    }
    if (EC)
      return failure("input_unavailable", EC.message());
    return Out.finish();
  }
  if (Extension == ".apk" || Extension == ".ipa") {
    if (!Extract && !Member && !Out.hasTable())
      return Out.finish();
    const auto Size = number(Out.Summary, {"file_size"});
    if (!Size)
      return failure("input_unavailable", "Expected a local mobile package");
    try {
      LocalZip Zip(Path);
      auto Members = Zip.inventory(*Size, CheckStop);
      if (Extract || Dalvik || (Member && !Out.wants("members"))) {
        const auto *Selected =
            uniqueMember(Members, Member.value_or("classes.dex"));
        if (!Selected)
          return failure("invalid_selection",
                         "Choose an available, unambiguous member");
        const auto &Record = Selected->Record;
        if (Dalvik && !StringRef(Record.Path).ends_with(".dex"))
          return failure("invalid_selection",
                         "Choose a DEX member for Dalvik tables");
        const auto Decoded = Zip.decode(*Selected, CheckStop);
        const auto Base = Record.Compression
                              ? std::nullopt
                              : std::optional(Record.StoredOffset);
        if (Extract)
          return publishExtracted(Decoded, Destination, Stop);
        if (!Dalvik)
          return nestedNative(Decoded, Record.Path,
                              Extension == ".apk" ? "apk" : "ipa", Base,
                              Request, Stop);
        androidRows(Decoded, Record.Path, ".dex", Out, Base);
        return Out.finish();
      }
      for (const auto &Member : Members) {
        if (Out.stopped())
          break;
        const auto &M = Member.Record;
        Field Row{"mobile.member." + M.ID, M.Path, hex(M.Size), M.Kind};
        appendSpan(Row, Coordinate::File, M.StoredOffset, M.StoredSize);
        if (M.Compression)
          appendSpan(Row, Coordinate::Decoded, 0, M.Size, M.ID);
        if (M.available())
          Row.Evidence["extract_member"] = M.ID;
        else
          Row.Status = "unsupported_encoding";
        Out.add(std::move(Row));
      }
    } catch (const web::Error &Issue) {
      if (Out.stopped())
        return failure("cancelled", "Mobile inventory cancelled");
      return failure("artifact_reader_error", Issue.what());
    } catch (const mobile::Error &Issue) {
      return failure("artifact_reader_error", Issue.what());
    }
  } else if (Extract) {
    return failure("read_only",
                   "Standalone mobile input has no members to extract");
  } else if (Dalvik && (Extension == ".dex" || Extension == ".smali")) {
    auto Input = MemoryBuffer::getFile(pathToUTF8(Path), false, false);
    if (!Input)
      return failure("input_unavailable", Input.getError().message());
    try {
      androidRows((*Input)->getBuffer(), pathToUTF8(Path.filename()), Extension,
                  Out);
    } catch (const mobile::Error &Issue) {
      return failure("artifact_reader_error", Issue.what());
    }
  } else if (Out.wants("members")) {
    Field Row{"mobile.input", pathToUTF8(Path.filename()), Extension,
              "Standalone local input"};
    appendSpan(Row, Coordinate::File, 0, number(Out.Summary, {"file_size"}));
    Out.add(std::move(Row));
  }
  return Out.finish();
}

#ifdef NEVERD_ENABLE_WEB_ANALYSIS
json::Object editWeb(const std::filesystem::path &Path,
                     const json::Object &Request, StopProbe Stop) {
  const auto Action = Request.getString("action").value_or("");
  const auto Extension = StringRef(pathToUTF8(Path.extension())).lower();
  if (!llvm::is_contained({".js", ".mjs", ".cjs"}, Extension))
    return failure("read_only", "Only the verified direct JavaScript rewrite "
                                "profile produces an edited copy");
  const auto *Plan = Request.getObject("plan");
  if (Action != "prepare") {
    if (!Plan || Plan->getInteger("schema_version") != 1 ||
        Plan->getString("format") != "web" ||
        Plan->getString("mode") != "web_rewrite")
      return failure("invalid_plan", "Expected a Web source rewrite plan v1");
  }
  try {
    web::Session Session;
    auto Preview = document(Session.preview(pathToUTF8(Path), ""));
    if (!Preview)
      return readerFailure(Preview.takeError());
    auto Snapshot = document(
        Session.commit(Preview->getString("preview_token").value_or("")));
    if (!Snapshot)
      return readerFailure(Snapshot.takeError());
    const auto Revision = Snapshot->getString("revision").value_or("");
    auto Entries = document(Session.artifacts(Revision, 0, 1));
    if (!Entries)
      return readerFailure(Entries.takeError());
    const auto *Rows = Entries->getArray("items");
    if (!Rows || Rows->size() != 1)
      return failure("read_only",
                     "Choose a single direct JavaScript source artifact");
    const auto &Source = *Rows->front().getAsObject();
    const auto Digest = Source.getString("blob_sha256");
    if (!Digest)
      return failure("read_only", "Expected a direct source snapshot");
    if (Action == "prepare")
      return json::Object{
          {"schema_version", 1},
          {"status", "ok"},
          {"plan", json::Object{{"schema_version", 1},
                                {"format", "web"},
                                {"profile", "direct-js"},
                                {"mode", "web_rewrite"},
                                {"sha256", Digest->str()},
                                {"goal", Extension == ".mjs"   ? "module"
                                         : Extension == ".cjs" ? "commonjs"
                                                               : "script"},
                                {"pass", "constant_folding"},
                                {"operations", json::Array{}}}}};
    if (Plan->getString("profile") != "direct-js" ||
        !Plan->getArray("operations") || !Plan->getArray("operations")->empty())
      return failure("invalid_plan",
                     "Expected a bound direct JavaScript rewrite");
    if (Plan->getString("sha256") != Digest)
      return failure("stale_plan",
                     "The original JavaScript source digest changed");
    const auto Goal = Plan->getString("goal");
    const auto Pass = Plan->getString("pass");
    if (!Goal || !Pass)
      return failure("invalid_plan",
                     "A Web rewrite plan requires a parse goal and a pass");
    auto Parsed = document(Session.analyzeSource(
        Revision, Source.getString("artifact_id").value_or(""), *Goal));
    if (!Parsed)
      return readerFailure(Parsed.takeError());
    auto Analysis = document(Session.analyzeSourceRewrite(
        Revision, Parsed->getString("source_id").value_or(""), *Pass));
    if (!Analysis)
      return readerFailure(Analysis.takeError());
    const auto Receipt = Analysis->getString("export_receipt");
    if (Stop && Stop())
      return failure("cancelled", "Web rewrite cancelled");
    if (!Receipt || Receipt->empty())
      return failure("read_only",
                     "The selected pass did not yield a verified candidate");
    const auto RewriteID = Analysis->getString("rewrite_id").value_or("");
    json::Array Changes;
    for (uint64_t Offset = 0;;) {
      if (Stop && Stop())
        return failure("cancelled", "Web rewrite cancelled");
      auto Page = document(
          Session.sourceRewriteRecords(Revision, RewriteID, Offset, 128));
      if (!Page)
        return readerFailure(Page.takeError());
      const auto *Items = Page->getArray("items");
      if (!Items)
        break;
      for (const auto &V : *Items) {
        const auto &Row = *V.getAsObject();
        if (Row.getString("status") != "accepted")
          continue;
        if (Changes.size() >= 256)
          return failure("budget_exceeded",
                         "Rewrite exceeds the edit preview range limit");
        const auto Old = number(Row, {"source_byte_offset"});
        const auto OldSize = number(Row, {"source_byte_length"});
        const auto New = number(Row, {"candidate_byte_offset"});
        const auto NewSize = number(Row, {"candidate_byte_length"});
        if (!Old || !OldSize || !New || !NewSize)
          return failure("validation_failed",
                         "Verified rewrite is missing byte ranges");
        Changes.push_back(json::Object{
            {"field", label(Row, {"record_id"})},
            {"range", spanJSON({Coordinate::File, *Old, *OldSize})},
            {"output_range", spanJSON({Coordinate::File, *New, *NewSize})},
            {"evidence", json::Object(Row)}});
      }
      auto Next = number(*Page, {"next_offset"});
      if (!Next)
        break;
      Offset = *Next;
    }
    json::Object Result{{"schema_version", 1},
                        {"status", "ok"},
                        {"published", false},
                        {"input_sha256", Digest->str()},
                        {"changes", std::move(Changes)},
                        {"signature_impact", "not_applicable"}};
    if (Action == "apply") {
      const auto Output = Request.getString("output");
      if (!Output || Output->empty() || Output->contains('\0'))
        return failure("invalid_request",
                       "A new Web output directory is required");
      auto Live = MemoryBuffer::getFile(pathToUTF8(Path), false, false, true);
      if (!Live || toHex(sha256(arrayRefFromStringRef((*Live)->getBuffer())),
                         /*LowerCase=*/true) != *Digest)
        return failure("stale_plan", "The source changed during export");
      if (Stop && Stop())
        return failure("cancelled", "Web rewrite cancelled");
      const auto Text =
          Session.exportSourceRewrite(Revision, RewriteID, *Receipt, *Output);
      auto Verified = document(Text);
      if (!Verified)
        return readerFailure(Verified.takeError());
      Result["audit"] = std::move(*Verified);
      Result["published"] = true;
    }
    Result["verification"] = std::move(*Analysis);
    return Result;
  } catch (const web::Error &Issue) {
    return failure("artifact_reader_error", Issue.what());
  }
}

json::Object inspectWeb(const std::filesystem::path &Path,
                        const json::Object &Request, const Query &Filter,
                        StopProbe Stop) {
  Report Out("", Filter, Stop);
  const auto Extension = StringRef(pathToUTF8(Path.extension())).lower();
  const auto Profile = Request.getString("profile").value_or(Extension);
  baseSummary(Out, Path, "web", Profile, "artifact");
  const bool Extract = Request.getString("action") == "extract";
  const bool Bun = Profile == "bun";
  const auto SEAProfiles = web::seaProfiles();
  const bool SEA = llvm::is_contained(SEAProfiles, Profile.str());
  const bool Pkg = Profile == StringRef(web::PkgProfile);
  const bool Nexe = Profile == StringRef(web::NexeProfile);
  const bool Wails = Profile == StringRef(web::WailsProfile) ||
                     Profile == StringRef(web::WailsPEProfile);
  const bool Tauri = Profile == StringRef(web::TauriProfile);
  const bool DataPack = Profile == StringRef(web::DataPackProfile) ||
                        Profile == StringRef(web::WebViewDataPackProfile);
  Out.Summary["can_export_artifacts"] = Bun || Wails || Tauri || DataPack;
  Out.tables(
      {{"members", "Local Artifacts"}, {"records", "Structure Records"}});
  if (Bun)
    Out.tables({{"regions", "Bundle Storage Regions"}});
  try {
    web::Session Session;
    auto Preview = document(Session.preview(pathToUTF8(Path), ""));
    if (!Preview)
      return readerFailure(Preview.takeError());
    if (Out.stopped())
      return failure("cancelled", "Web inspection cancelled");
    const auto Token = Preview->getString("preview_token");
    if (!Token)
      return failure("artifact_reader_error", "No admitted Web artifact");
    auto Snapshot = document(Session.commit(*Token));
    if (!Snapshot)
      return readerFailure(Snapshot.takeError());
    const auto Revision = Snapshot->getString("revision").value_or("");
    Out.Summary["snapshot_id"] = *Preview->get("snapshot_id");
    const auto addItems = [&](const json::Object &Page, StringRef Root) {
      uint64_t Index = number(Page, {"offset"}).value_or(0);
      for (const auto &V : *Page.getArray("items")) {
        if (Out.stopped())
          break;
        const auto &Item = *V.getAsObject();
        auto ID = label(Item, {"member_id", "region_id", "node_id",
                               "resource_id", "module_id", "script_id",
                               "entry_id", "artifact_id", "id"});
        if (ID.empty())
          ID = std::to_string(Index);
        ++Index;
        const auto Begin = number(Item, {"start_byte", "body_byte_offset"});
        const auto End = number(Item, {"end_byte"});
        auto Size = number(
            Item, {"byte_length", "size", "size_bytes", "body_byte_length"});
        if (!Size && Begin && End && *Begin <= *End)
          Size = *End - *Begin;
        auto Name = label(Item, {"display_name", "kind", "type"});
        Field Row{"web." + ID, Name.empty() ? ID : Name, Size ? hex(*Size) : "",
                  label(Item, {"availability"})};
        Row.Evidence = Item;
        const auto Owner = label(Item, {"storage_artifact_id"});
        const auto Physical =
            number(Item, {"original_byte_offset", "stored_byte_offset",
                          "stored_container_offset", "container_byte_offset",
                          "byte_offset", "offset"});
        const auto Stored = number(Item, {"stored_byte_length"});
        appendSpan(Row, Coordinate::File, Physical, Stored ? Stored : Size,
                   Owner.empty() || Owner == Root ? StringRef()
                                                  : StringRef(Owner));
        const bool Source = Profile == ".js" || Profile == ".mjs" ||
                            Profile == ".cjs" || Profile == "direct-js" ||
                            Profile == ".html" || Profile == ".htm" ||
                            Profile == "html";
        if (Source && !Physical && std::filesystem::is_regular_file(Path))
          appendSpan(Row, Coordinate::File, Begin, Size);
        appendSpan(
            Row, Coordinate::Decoded,
            number(Item, {"expanded_byte_offset", "decoded_byte_offset"}), Size,
            ID);
        Out.add(std::move(Row));
      }
    };
    if (Out.wants("members")) {
      for (uint64_t Offset = 0; !Out.stopped();) {
        auto Page = document(Session.artifacts(Revision, Offset, Filter.Limit));
        if (!Page)
          return readerFailure(Page.takeError());
        addItems(*Page, "");
        const auto Next = number(*Page, {"next_offset"});
        if (!Next)
          break;
        Offset = *Next;
      }
    } else if (Out.wants("records") || Out.wants("regions") || Extract) {
      auto First = document(Session.artifacts(Revision, 0, 1));
      if (!First)
        return readerFailure(First.takeError());
      const auto *Items = First->getArray("items");
      if (!Items || Items->empty())
        return Out.finish();
      const auto Artifact = Request.getString("artifact")
                                .value_or(Items->front()
                                              .getAsObject()
                                              ->getString("artifact_id")
                                              .value_or(""));
      std::string Extraction;
      StringRef IDKey = "extraction_id";
      if (Profile == ".asar" || Profile == "asar")
        Extraction = Session.extractAsar(Revision, Artifact);
      else if (Bun)
        Extraction = Session.extractBun(Revision, Artifact);
      else if (SEA)
        Extraction = Session.extractSEA(Revision, Artifact, Profile);
      else if (Profile == "node-sea")
        return failure("invalid_selection",
                       "Choose an exact Node SEA producer profile");
      else if (Pkg)
        Extraction = Session.extractPkg(Revision, Artifact, Profile);
      else if (Nexe)
        Extraction = Session.extractNexe(Revision, Artifact, Profile);
      else if (Wails)
        Extraction = Session.extractWails(Revision, Artifact, Profile);
      else if (DataPack)
        Extraction = Session.extractDataPack(Revision, Artifact, Profile);
      else if (Tauri) {
        const auto Address = number(Request, {"initializer"});
        if (!Address)
          return failure(
              "invalid_selection",
              "The Tauri profile requires a native initializer address");
        if (!web::tauriAvailable())
          return failure("unsupported_profile",
                         "Tauri Brotli support is unavailable in this build");
        const auto Input = Session.nativeInput(Revision, Artifact);
        Extraction = Session.extractTauri(
            Revision, Artifact, tauriInitializer(Input, *Address), Profile);
      } else if (Profile == ".html" || Profile == ".htm" || Profile == "html") {
        Extraction = Session.analyzeHTML(Revision, Artifact);
        IDKey = "html_id";
      } else if (Profile == ".map" || Profile == "source-map") {
        Extraction = Session.analyzeSourceMap(Revision, Artifact);
        IDKey = "map_id";
      } else if (Profile == ".zip" || Profile == ".tgz" || Profile == ".tar") {
        Extraction = Session.extractPackageArchive(Revision, Artifact,
                                                   Profile.drop_front());
        IDKey = "archive_id";
      } else if (Profile == ".mjs" || Profile == ".cjs" || Profile == ".js" ||
                 Profile == "direct-js") {
        const auto Mode = Extension == ".mjs"   ? "module"
                          : Extension == ".cjs" ? "commonjs"
                                                : "script";
        Extraction = Session.analyzeSource(Revision, Artifact, Mode);
        IDKey = "source_id";
      } else {
        return failure("unsupported_profile",
                       "No structure reader for this Web profile");
      }
      auto Parsed = document(Extraction);
      if (!Parsed)
        return readerFailure(Parsed.takeError());
      const auto ID = Parsed->getString(IDKey);
      if (!ID)
        return failure("artifact_reader_error",
                       "No admitted records for the selected profile");
      if (Extract) {
        const auto Output = Request.getString("output");
        if (!Output || Output->empty() || Output->contains('\0'))
          return failure("invalid_request",
                         "A new Web output directory is required");
        if (Out.stopped())
          return failure("cancelled", "Web extraction cancelled");
        std::string Exported;
        if (Bun)
          Exported = Session.exportBun(Revision, *ID, *Output);
        else if (Wails)
          Exported = Session.exportWails(Revision, *ID, *Output);
        else if (Tauri)
          Exported = Session.exportTauri(Revision, *ID, *Output);
        else if (DataPack)
          Exported = Session.exportDataPack(Revision, *ID, *Output);
        else
          return failure("read_only",
                         "This Web profile has no qualified export");
        auto Receipt = document(Exported);
        if (!Receipt)
          return readerFailure(Receipt.takeError());
        if (Receipt->getString("status") != "ok")
          return failure("export_failed",
                         "Web reader did not complete the export");
        return json::Object{{"schema_version", 1},
                            {"status", "ok"},
                            {"published", true},
                            {"audit", std::move(*Receipt)}};
      }
      Out.Summary["structure"] = json::Object(*Parsed);
      for (uint64_t Offset = 0; !Out.stopped();) {
        const auto Count = std::min<uint64_t>(Filter.Limit, 128);
        const auto Fetch = [&]() {
          if (IDKey == "map_id")
            return Session.sourceMapSegments(Revision, *ID, Offset, Count);
          if (IDKey == "html_id")
            return Session.htmlRecords(Revision, *ID, "scripts", Offset, Count);
          if (IDKey == "archive_id")
            return Session.packageArchiveRecords(Revision, *ID, Offset, Count);
          if (IDKey == "source_id")
            return Session.sourceNodes(Revision, *ID, Offset, Count);
          if (Bun)
            return Session.bunRecords(
                Revision, *ID, Out.wants("regions") ? "regions" : "modules",
                Offset, Count);
          if (SEA)
            return Session.seaRecords(Revision, *ID, Offset, Count);
          if (Pkg)
            return Session.pkgRecords(Revision, *ID, "members", Offset, Count);
          if (Nexe)
            return Session.nexeRecords(Revision, *ID, "members", Offset, Count);
          if (Wails)
            return Session.wailsRecords(Revision, *ID, "members", Offset,
                                        Count);
          if (DataPack)
            return Session.dataPackRecords(Revision, *ID, Offset, Count);
          if (Tauri)
            return Session.tauriRecords(Revision, *ID, Offset, Count);
          return Session.asarRecords(Revision, *ID, Offset, Count);
        };
        auto Page = document(Fetch());
        if (!Page)
          return readerFailure(Page.takeError());
        if (!Page->getArray("items"))
          break;
        addItems(*Page, Artifact);
        const auto Next = number(*Page, {"next_offset"});
        if (!Next)
          break;
        Offset = *Next;
      }
    }
  } catch (const web::Error &Issue) {
    return failure(Out.stopped() ? "cancelled" : "artifact_reader_error",
                   Issue.what());
  }
  return Out.finish();
}

#endif // NEVERD_ENABLE_WEB_ANALYSIS

} // namespace

std::optional<json::Object>
inspectDomainArtifact(const std::filesystem::path &Path,
                      const json::Object &Request, StopProbe Stop) {
  const auto Action = Request.getString("action").value_or("inspect");
  if (Request.get("action") && !Request.getString("action"))
    return failure("invalid_request", "Expected a string action");
  if (Request.get("input_kind") && !Request.getString("input_kind"))
    return failure("invalid_request", "Expected a string input kind");
  if (Request.get("tables") && Action != "inspect")
    return failure("invalid_request",
                   "Only inspection accepts a list of tables");
  if (Path.empty() || Action == "capabilities")
    return std::nullopt;
  const auto Selected = family(Path, Request);
  if (!Selected)
    return std::nullopt;
  if (Request.get("schema_version") &&
      Request.getInteger("schema_version") != 1)
    return failure("invalid_request",
                   "Expected object inspector schema version 1");
  if (Action == "bytes") {
    const auto *Range = Request.getObject("range");
    if (*Selected != Family::IOS || !Range || !Range->get("source") ||
        StringRef(pathToUTF8(Path.extension())).lower() != ".app")
      return std::nullopt;
    const auto Name = Range->getString("source");
    if (!Name)
      return failure("invalid_selection", "Expected a local app bundle member");
    auto Member = appMember(Path, *Name);
    if (!Member)
      return failure("invalid_selection", toString(Member.takeError()));
    auto Options = Request;
    auto Physical = *Range;
    Physical.erase("source");
    Options["range"] = std::move(Physical);
    auto Report = inspect(*Member, Options, Stop);
    if (auto *Location = Report.getObject("range"))
      (*Location)["source"] = Name->str();
    return Report;
  }
  if (Action == "extract") {
    auto Filter = readQuery(Request);
    if (!Filter)
      return failure("invalid_request", toString(Filter.takeError()));
    if (*Selected == Family::Android || *Selected == Family::IOS)
      return inspectMobile(*Selected, Path, Request, *Filter, Stop);
    if (*Selected == Family::JVM || *Selected == Family::Lua ||
        *Selected == Family::Python)
      return inspectManaged(*Selected, Path, Request, *Filter, Stop);
#ifdef NEVERD_ENABLE_WEB_ANALYSIS
    if (*Selected == Family::Web)
      return inspectWeb(Path, Request, *Filter, Stop);
#endif
    return failure("read_only",
                   "This profile has no member export in Object Inspector");
  }
  if (Action != "inspect") {
    if (Action != "prepare" && Action != "preview" && Action != "apply")
      return failure("invalid_request", "Unknown artifact inspector action");
    if (*Selected == Family::Model)
      return editModel(Path, Request, Stop);
#ifdef NEVERD_ENABLE_WEB_ANALYSIS
    if (*Selected == Family::Web)
      return editWeb(Path, Request, Stop);
#endif
    return failure("read_only", "The selected artifact profile is read-only");
  }
  return inspectTables(
      Request, Stop, [&](const json::Object &Page) -> json::Object {
        auto Filter = readQuery(Page);
        if (!Filter)
          return failure("invalid_request", toString(Filter.takeError()));
        switch (*Selected) {
        case Family::Model:
          return inspectModel(Path, Page, *Filter, Stop);
        case Family::Web:
#ifdef NEVERD_ENABLE_WEB_ANALYSIS
          return inspectWeb(Path, Page, *Filter, Stop);
#else
    return failure("unsupported_profile",
                   "Offline Web support is disabled in this build");
#endif
        case Family::JVM:
        case Family::Python:
        case Family::Lua:
          return inspectManaged(*Selected, Path, Page, *Filter, Stop);
        case Family::Android:
        case Family::IOS:
          return inspectMobile(*Selected, Path, Page, *Filter, Stop);
        }
        llvm_unreachable("unknown artifact reader");
      });
}

} // namespace neverd::sdk

//===- ObjectEditor.cpp - Bound plans for native artifact edits -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Validate structure-owned fields and publish an independently reparsed copy.
//
//===----------------------------------------------------------------------===//

#include "ObjectInspectorInternal.h"

#include "neverd/loader/Apple/Img4.h"
#include "neverd/loader/ISO/ISO9660.h"
#include "neverd/loader/RPX/RPXModule.h"
#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/XBE/XboxDisc.h"
#include "neverd/object/Limits.h"
#include "neverd/object/PEChecksum.h"
#include "neverd/patch/Limits.h"
#include "neverd/patch/PatchOverlay.h"
#include "neverd/support/AtomicOutput.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/LoadProgress.h"
#include "neverd/support/NumericInput.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Object/Archive.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>

using namespace llvm;
namespace neverd::object {
namespace {

constexpr uint64_t kWriteChunk = 1u << 20;

struct Change {
  std::string Field;
  uint64_t Offset;
  std::string Replacement;
};

std::string digest(StringRef Bytes, StopProbe Stop) {
  LoadProgress Control;
  Control.Stop = [](void *User) -> int {
    auto Probe = *static_cast<StopProbe *>(User);
    return Probe && Probe();
  };
  Control.StopUser = &Stop;
  const auto BytesHash = sha256(arrayRefFromStringRef(Bytes), Control);
  return toHex(BytesHash, /*LowerCase=*/true);
}

Expected<std::unique_ptr<MemoryBuffer>>
snapshot(StringRef Path, std::optional<int> OpenFD = std::nullopt) {
  sys::fs::file_status Status;
  if (auto EC = OpenFD ? sys::fs::status(*OpenFD, Status)
                       : sys::fs::status(Path, Status))
    return errorCodeToError(EC);
  if (!sys::fs::is_regular_file(Status))
    return createStringError(errc::invalid_argument,
                             "Expected a regular local file");
  if (Status.getSize() > neverd::limits::patch::kMaxInputFileBytes)
    return createStringError(errc::file_too_large,
                             "File exceeds the native edit snapshot limit");
  // TempFile is already open for reading and writing. Windows may mark
  // it delete-pending, which prevents reopening its name. Read the same
  // file the publisher owns, from offset zero after flushing the writer.
  auto Read = OpenFD ? MemoryBuffer::getOpenFile(
                           sys::fs::convertFDToNativeFile(*OpenFD), Path,
                           Status.getSize(), /*RequiresNullTerminator=*/true,
                           /*IsVolatile=*/true)
                     : MemoryBuffer::getFile(Path, /*IsText=*/false,
                                             /*RequiresNullTerminator=*/true,
                                             /*IsVolatile=*/true);
  if (!Read)
    return errorCodeToError(Read.getError());
  return std::move(*Read);
}

bool succeeded(const json::Object &Value) {
  return Value.getString("status") == "ok";
}

std::optional<uint64_t> quantity(const json::Object &Value, StringRef Key) {
  if (auto Text = Value.getString(Key))
    return parseUnsignedDecimalOrHex(*Text);
  return std::nullopt;
}

json::Object identity(const json::Object &Summary, StringRef Digest) {
  json::Object Binding{{"schema_version", 1},
                       {"mode", "byte_preserving"},
                       {"sha256", Digest.str()},
                       {"format", *Summary.get("format")},
                       {"profile", *Summary.get("profile")},
                       {"operations", json::Array{}}};
  for (const auto *Key : {"contract", "hardfork"})
    if (const auto *Value = Summary.get(Key))
      Binding[Key] = *Value;
  if (const auto *Slice = Summary.getObject("slice"))
    Binding["slice"] = *Slice->get("index");
  return Binding;
}

Error writeBytes(raw_fd_ostream &Output, StringRef Data, StopProbe Stop,
                 SHA256Stream &Expected) {
  while (!Data.empty()) {
    if (Stop && Stop())
      return createStringError(std::errc::operation_canceled,
                               "Export cancelled");
    const auto Chunk = Data.take_front(kWriteChunk);
    Output.write(Chunk.data(), Chunk.size());
    if (Output.has_error())
      return errorCodeToError(Output.error());
    Expected.update(Chunk);
    Data = Data.drop_front(Chunk.size());
  }
  return Error::success();
}

json::Object publish(StringRef Source, StringRef Destination, StringRef Input,
                     StringRef InputDigest, ArrayRef<Change> Changes,
                     const json::Object &Selection, json::Object Preview,
                     StopProbe Stop) {
  if (Destination.empty() || Destination.contains('\0'))
    return failure("invalid_request", "A valid new output path is required");
  sys::fs::file_status Dest;
  const auto Stat = sys::fs::status(Destination, Dest, /*follow=*/false);
  if (!Stat && sys::fs::exists(Dest))
    return failure("destination_exists",
                   "The output must name a new file distinct from the input");
  if (Stat && Stat != errc::no_such_file_or_directory)
    return failure("export_failed", Stat.message());

  auto Tmp = sys::fs::TempFile::create(Destination + ".tmp-%%%%%%");
  if (!Tmp)
    return failure("export_failed", toString(Tmp.takeError()));
  auto Cleanup = scope_exit([&] {
    if (!Tmp->TmpName.empty())
      consumeError(support::atomic_output::discardTemporaryOutput(*Tmp));
  });

  SHA256Stream Expected;
  {
    raw_fd_ostream Stream(Tmp->FD, /*shouldClose=*/false);
    auto Write = [&]() -> Error {
      uint64_t Cursor = 0;
      for (const auto &Edit : Changes) {
        if (auto Err = writeBytes(Stream, Input.slice(Cursor, Edit.Offset),
                                  Stop, Expected))
          return Err;
        if (auto Err = writeBytes(Stream, Edit.Replacement, Stop, Expected))
          return Err;
        Cursor = Edit.Offset + Edit.Replacement.size();
      }
      if (auto Err =
              writeBytes(Stream, Input.drop_front(Cursor), Stop, Expected))
        return Err;
      Stream.flush();
      return Stream.has_error() ? errorCodeToError(Stream.error())
                                : Error::success();
    }();
    if (Write) {
      Stream.clear_error();
      return failure(Stop && Stop() ? "cancelled" : "export_failed",
                     toString(std::move(Write)));
    }
  }

  // Recheck the bytes actually written. Digest comparison accounts for every
  // byte, including the original padding and every nonselected slice.
  const auto WrittenDigest = toHex(Expected.final(), /*LowerCase=*/true);
  {
    auto TempFile = snapshot(Tmp->TmpName, Tmp->FD);
    if (!TempFile)
      return failure("export_failed", toString(TempFile.takeError()));
    if (digest((*TempFile)->getBuffer(), Stop) != WrittenDigest)
      return failure("validation_failed",
                     "Temporary output differs from the plan");
    auto Reparsed =
        inspectNativeBuffer((*TempFile)->getMemBufferRef(), Selection, Stop);
    if (!succeeded(Reparsed))
      return Reparsed;
    for (const auto *Key :
         {"format", "profile", "file_kind", "architecture", "signature",
          "slice", "sbf_invariants", "evm_invariants", "commitment"}) {
      const auto *Before = Preview.getObject("summary")->get(Key);
      const auto *After = Reparsed.getObject("summary")->get(Key);
      if ((Before && !After) || (!Before && After) ||
          (Before && After && *Before != *After))
        return failure("validation_failed",
                       "Output artifact identity or layout changed");
    }
  }
  {
    auto Live = snapshot(Source);
    if (!Live)
      return failure("stale_plan", toString(Live.takeError()));
    if (digest((*Live)->getBuffer(), Stop) != InputDigest)
      return failure("stale_plan", "The input changed during export");
  }
  if (Stop && Stop())
    return failure("cancelled", "Export cancelled");
  std::error_code EC;
  auto Permissions =
      std::filesystem::status(
          std::filesystem::path(std::u8string(Source.begin(), Source.end())),
          EC)
          .permissions();
  if (EC)
    return failure("stale_plan", EC.message());
  std::error_code CleanupWarning;
  auto Committed = support::atomic_output::closeAndCommitTemporaryOutput(
      *Tmp, Destination, support::atomic_output::OutputMode::CreateNew,
      Permissions, &CleanupWarning);
  // The shared publisher consumes the temporary handle on every path.
  Cleanup.release();
  if (Committed)
    return failure("export_failed", toString(std::move(Committed)));

  Preview["published"] = true;
  Preview["output_sha256"] = WrittenDigest;
  auto *Checked = Preview.getArray("verified_invariants");
  Checked->push_back("complete_output_digest");
  Checked->push_back("original_input_digest");
  Checked->push_back("actual_output_reparsed");
  if (Preview.getObject("summary")->get("sbf_invariants"))
    Checked->push_back("sbf_vm_layout_and_relocations");
  if (Preview.getObject("summary")->get("evm_invariants"))
    Checked->push_back("evm_byte_arrays_and_commitment");
  if (CleanupWarning)
    Preview["cleanup_warning"] = CleanupWarning.message();
  return Preview;
}

struct MappedEdit {
  BinaryImage Image;
  patch::InputFile File;
  patch::PatchOverlay Overlay;
};

Expected<MappedEdit> mappedInput(StringRef Name, StringRef Format,
                                 const json::Object &Summary,
                                 StringRef InputDigest, StopProbe Stop) {
  if (Format != "elf" && Format != "macho" && Format != "pe")
    return createStringError(
        errc::not_supported,
        "Mapped bytes require a linked native ELF, Mach-O or PE image");
  const auto Path =
      std::filesystem::path(std::u8string(Name.begin(), Name.end()));
  BinaryLoadOptions Options;
  Options.Progress.Stop = [](void *User) -> int {
    const auto &Probe = *static_cast<StopProbe *>(User);
    return Probe && Probe();
  };
  Options.Progress.StopUser = &Stop;
  auto Image = loadBinary(Path, Options);
  if (!Image)
    return Image.takeError();
  if (Format == "pe" &&
      (Image->Arch == Arch::RISCV32 || Image->Arch == Arch::RISCV64))
    return createStringError(errc::not_supported,
                             "RISC-V UEFI profiles are read-only");
  if (Image->IsRelocatable)
    return createStringError(errc::not_supported,
                             "Mapped edit requires a linked image");
  auto File = patch::InputFile::open(Path, *Image);
  if (!File)
    return File.takeError();
  if (const auto *Slice = Summary.getObject("slice");
      Slice && quantity(*Slice, "file_offset") != File->base())
    return createStringError(
        errc::not_supported,
        "Mapped edits require the binary loader's selected slice");
  auto Bytes = File->view(0, File->size());
  if (!Bytes)
    return Bytes.takeError();
  if (digest(toStringRef(*Bytes), Stop) != InputDigest)
    return createStringError(errc::invalid_argument, "Input digest changed");
  return MappedEdit{std::move(*Image), std::move(*File), {}};
}

json::Object edit(StringRef Source, const json::Object &Request,
                  StopProbe Stop) {
  const auto Action = *Request.getString("action");
  const auto *Plan = Action == "prepare" ? nullptr : Request.getObject("plan");
  json::Object Selection;
  for (const auto *Key : {"input_kind", "profile", "contract", "hardfork"})
    if (const auto *Value = Request.get(Key))
      Selection[Key] = *Value;
  if (Request.get("slice")) {
    const auto Slice = Request.getInteger("slice");
    if (!Slice || *Slice < 0)
      return failure("invalid_selection", "Expected a nonnegative slice index");
    Selection["slice"] = *Slice;
  }
  if (Action != "prepare") {
    if (!Plan || Plan->getInteger("schema_version") != 1 ||
        Plan->getString("mode") != "byte_preserving" ||
        !Plan->getArray("operations"))
      return failure("invalid_plan", "Expected an object edit plan v1");
    if (Plan->getString("format") == "evm") {
      Selection["input_kind"] = "evm";
      for (const auto *Key : {"profile", "contract", "hardfork"})
        if (!Selection.get(Key))
          if (const auto *Value = Plan->get(Key))
            Selection[Key] = *Value;
    }
    if (Plan->get("slice")) {
      const auto Slice = Plan->getInteger("slice");
      if (!Slice || *Slice < 0)
        return failure("invalid_plan",
                       "Expected a nonnegative plan slice index");
      if (Selection.get("slice") && Selection.getInteger("slice") != Slice)
        return failure("stale_plan", "The plan selects a different slice");
      Selection["slice"] = *Slice;
    }
  }

  auto File = snapshot(Source);
  if (!File)
    return failure("input_unavailable", toString(File.takeError()));
  const auto Buffer = (*File)->getMemBufferRef();
  const auto Input = Buffer.getBuffer();
  if (Plan && !Plan->getArray("operations")->empty())
    Selection["check_container_signatures"] = true;
  if (Plan && Plan->getString("format") == "sbf")
    Selection["verify_sbf_layout"] = true;
  auto Report = inspectNativeBuffer(Buffer, Selection, Stop);
  if (!succeeded(Report))
    return Report;
  const auto &Summary = *Report.getObject("summary");
  const auto InputDigest = digest(Input, Stop);
  auto Current = identity(Summary, InputDigest);
  if (Action == "prepare")
    return json::Object{
        {"schema_version", 1}, {"status", "ok"}, {"plan", std::move(Current)}};

  for (const auto *Key :
       {"sha256", "format", "profile", "slice", "contract", "hardfork"}) {
    const auto *Declared = Plan->get(Key);
    const auto *Actual = Current.get(Key);
    if ((Declared && !Actual) || (!Declared && Actual) ||
        (Declared && Actual && *Declared != *Actual))
      return failure("stale_plan",
                     "Input digest, format, profile or slice changed");
  }

  const auto &Operations = *Plan->getArray("operations");
  if (Operations.size() > object::limits::kMaxOperations)
    return failure("budget_exceeded", "Too many structured edits");
  const bool Signed =
      Summary.getString("signature") == "present_unverified" ||
      Summary.getString("container_signature") == "present_unverified";
  // Consent belongs to the current export, not to an imported plan. In
  // particular, it never authorizes a mapped write or a legacy field edit.
  if (Signed && !Operations.empty() &&
      (Request.getBoolean("acknowledge_signature_impact") != true ||
       !llvm::all_of(Operations, [](const json::Value &Item) {
         const auto *Op = Item.getAsObject();
         return Op && Op->getString("kind") == "stored_field";
       })))
    return failure(
        "input_signed",
        "Signed input requires confirmation for a stored-field copy");
  std::vector<Change> Changes;
  std::optional<MappedEdit> Mapped;
  for (const auto &Operation : Operations) {
    if (Stop && Stop())
      return failure("cancelled", "Edit preview cancelled");
    const auto *Entry = Operation.getAsObject();
    const auto Op =
        Entry ? Entry->getString("kind").value_or("field") : "field";
    if (Op != "field" && Op != "mapped_bytes" && Op != "stored_field")
      return failure("invalid_plan", "Unknown edit operation");
    const auto Field = Op == "mapped_bytes"
                           ? std::optional(StringRef("mapped_bytes"))
                       : Entry ? Entry->getString("field")
                               : std::nullopt;
    const auto Old = Entry ? Entry->getString("old_bytes") : std::nullopt;
    const auto New = Entry ? Entry->getString("new_bytes") : std::nullopt;
    if (!Field || Field->empty() || !Old || !New || Old->empty() ||
        Old->size() > 2 * object::limits::kMaxFieldBytes || Old->size() % 2 ||
        New->size() != Old->size())
      return failure("invalid_plan",
                     "Expected a field id and bounded equal-width byte values");
    std::string Before, After;
    if (!tryGetFromHex(*Old, Before) || !tryGetFromHex(*New, After))
      return failure("invalid_plan",
                     "Edit bytes must be pairs of hexadecimal digits");
    const auto Format = Summary.getString("format");
    if (Op == "mapped_bytes") {
      const auto Address = quantity(*Entry, "va");
      if (!Address)
        return failure("invalid_plan",
                       "A mapped edit requires a virtual address");
      if (!Mapped) {
        auto Opened = mappedInput(Source, Format.value_or(""), Summary,
                                  InputDigest, Stop);
        if (!Opened)
          return failure("read_only", toString(Opened.takeError()));
        Mapped = std::move(*Opened);
      }
      auto Target = Mapped->Overlay.admit(Mapped->Image, Mapped->File, *Address,
                                          Before.size());
      if (!Target)
        return failure("read_only", toString(Target.takeError()));
      if (Input.substr(Target->FileOffset, Before.size()) != Before)
        return failure("stale_plan", "Original mapped bytes changed");
      if (auto Err = Mapped->Overlay.apply(
              Mapped->Image, Mapped->File, *Address,
              arrayRefFromStringRef(After), patch::PatchKind::Bytes))
        return failure("read_only", toString(std::move(Err)));
      Changes.push_back({Field->str(), Target->FileOffset, std::move(After)});
      continue;
    }
    StringRef Table;
    if (Op == "stored_field") {
      Table = Entry->getString("table").value_or("");
      if (Table.empty())
        return failure("invalid_plan",
                       "A stored field requires its owning table");
    } else if (((Format == "elf" || Format == "sbf") &&
                Field->starts_with("elf.note.")) ||
               (Format == "macho" && Field->starts_with("macho.note.")))
      Table = "notes";
    else if ((Format == "pe" && *Field == "pe.metadata.trailer") ||
             (Format == "coff" && Field->starts_with("coff.metadata.")))
      Table = "metadata";
    else if (Format == "pe" && Field->starts_with("pe.optional."))
      Table = "headers";
    else if (Format == "pe" && Field->starts_with("pe.version."))
      Table = "version";
    else if (Format == "evm" && *Field == "evm.annotation.label")
      Table = "annotations";
    else
      return failure("read_only",
                     "This field has no qualified structured writer");

    if (Format == "evm" && !llvm::all_of(After, [](unsigned char C) {
          return C >= 0x20 && C < 0x7f && C != '"' && C != '\\';
        }))
      return failure("invalid_plan",
                     "Annotation edits require plain printable ASCII");
    auto Query = Selection;
    Query["table"] = Table;
    Query["field"] = Field->str();
    auto Candidate = inspectNativeBuffer(Buffer, Query, Stop);
    if (!succeeded(Candidate))
      return Candidate;
    const auto *Rows = Candidate.getArray("rows");
    if (Rows->size() != 1)
      return failure("read_only",
                     "The field is missing or has conflicting owners");
    const auto &Row = *Rows->front().getAsObject();
    if (Op == "stored_field") {
      const auto *Copy = Row.getObject("copy_edit");
      if (!Copy || Copy->getString("table") != Table)
        return failure("read_only", "The field has no stored copy encoding");
    } else if (Row.getBoolean("editable") != true)
      return failure("read_only", "The field has no writable file span");
    const auto &Physical = *Row.getArray("encoding")->front().getAsObject();
    const auto At = quantity(Physical, "start");
    const auto Size = quantity(Physical, "size");
    if (!At || !Size || *Size != Before.size() ||
        Input.substr(*At, *Size) != Before)
      return failure("stale_plan",
                     "Original field bytes or byte width changed");
    Changes.push_back({Field->str(), *At, std::move(After)});
  }

  llvm::sort(Changes, [](const Change &A, const Change &B) {
    return A.Offset < B.Offset;
  });
  if (Mapped) {
    // Reconcile the canonical overlay with the file-relative plan. Validation,
    // replay and export use the same changed runs.
    for (auto &Edit : Changes) {
      if (Edit.Field != "mapped_bytes")
        continue;
      auto Run = Mapped->Overlay.rows().lower_bound(Edit.Offset);
      if (Run != Mapped->Overlay.rows().begin())
        --Run;
      std::string Replay =
          Input.substr(Edit.Offset, Edit.Replacement.size()).str();
      for (; Run != Mapped->Overlay.rows().end() &&
             Run->first < Edit.Offset + Replay.size();
           ++Run) {
        const auto &Patch = Run->second;
        if (Edit.Offset >= Patch.FileOffset + Patch.size())
          continue;
        const auto Start = std::max(Edit.Offset, Patch.FileOffset);
        const auto End = std::min(Edit.Offset + Replay.size(),
                                  Patch.FileOffset + Patch.size());
        std::copy_n(Patch.Current.begin() + (Start - Patch.FileOffset),
                    End - Start, Replay.begin() + (Start - Edit.Offset));
      }
      if (Edit.Replacement != Replay)
        return failure("conflicting_edits",
                       "Mapped overlay disagrees with overlapping edits");
      Edit.Replacement = std::move(Replay);
    }
  }
  if (Summary.getString("format") == "pe" &&
      llvm::any_of(Changes, [&](const Change &Edit) {
        return Input.substr(Edit.Offset, Edit.Replacement.size()) !=
               Edit.Replacement;
      })) {
    auto Headers = Selection;
    Headers["table"] = "headers";
    Headers["field"] = "pe.optional.CheckSum";
    auto Header = inspectNativeBuffer(Buffer, Headers, Stop);
    if (!succeeded(Header))
      return Header;
    const auto &Checksum = *Header.getArray("rows")->front().getAsObject();
    const auto &Loc = *Checksum.getArray("encoding")->front().getAsObject();
    const auto At = *quantity(Loc, "start");
    const auto Explicit = llvm::any_of(Changes, [](const Change &Edit) {
      return Edit.Field == "pe.optional.CheckSum";
    });
    if (!Explicit && llvm::support::endian::read32le(Input.data() + At)) {
      // Compute the checksum of the candidate bytes using the owning PE
      // checksum algorithm and the sorted output ranges.
      size_t Current = 0;
      const auto Value =
          computePEChecksum(Input.size(), At, [&](uint64_t Index) {
            if (Stop && Index % kWriteChunk == 0 && Stop())
              throw LoadCancelled{};
            while (Current < Changes.size() &&
                   Index >= Changes[Current].Offset +
                                Changes[Current].Replacement.size())
              ++Current;
            const char Byte =
                Current < Changes.size() && Index >= Changes[Current].Offset
                    ? Changes[Current]
                          .Replacement[Index - Changes[Current].Offset]
                    : Input[Index];
            return static_cast<uint8_t>(Byte);
          });
      if (!Value)
        return failure("validation_failed",
                       "Cannot compute the candidate PE checksum");
      std::string Bytes(sizeof(uint32_t), '\0');
      llvm::support::endian::write32le(Bytes.data(), *Value);
      // Keep the write cursor ordered across fields on either side.
      auto Position = llvm::lower_bound(
          Changes, At, [](const Change &Edit, uint64_t Offset) {
            return Edit.Offset < Offset;
          });
      Changes.insert(Position, {"pe.optional.CheckSum", At, std::move(Bytes)});
    }
  }
  uint64_t End = 0;
  json::Array Ranges;
  for (const auto &Change : Changes) {
    if (Change.Offset < End)
      return failure("conflicting_edits", "Structured edits overlap");
    End = Change.Offset + Change.Replacement.size();
    const auto Original = Input.slice(Change.Offset, End);
    const StringRef Result = Change.Replacement;
    size_t Offset = 0;
    while (Offset < Result.size()) {
      if (Original[Offset] == Result[Offset]) {
        ++Offset;
        continue;
      }
      const auto Begin = Offset++;
      while (Offset < Result.size() && Original[Offset] != Result[Offset])
        ++Offset;
      if (Ranges.size() == object::limits::kMaxAffectedRanges)
        return failure("budget_exceeded",
                       "Plan exceeds the affected range limit");
      Ranges.push_back(json::Object{
          {"field", Change.Field},
          {"range",
           spanJSON({Coordinate::File, Change.Offset + Begin, Offset - Begin})},
          {"before", toHex(Original.slice(Begin, Offset), /*LowerCase=*/true)},
          {"after", toHex(Result.slice(Begin, Offset), /*LowerCase=*/true)}});
    }
  }

  if (Summary.getString("format") == "evm") {
    Selection["input_kind"] = "evm";
    Selection["profile"] = *Summary.get("profile");
  }
  const auto Destination = Request.getString("output");
  if (Action == "apply" && !Destination)
    return failure("invalid_request",
                   "Applying a plan requires a new output path");
  const bool SignatureAffected = Signed && !Ranges.empty();
  json::Object Preview{
      {"schema_version", 1},
      {"status", "ok"},
      {"summary", json::Object(Summary)},
      {"input_sha256", InputDigest},
      {"published", false},
      {"changes", std::move(Ranges)},
      {"signature_impact", SignatureAffected ? "may_be_invalid" : "preserved"},
      {"verified_invariants",
       json::Array{"plan_binding", "expected_bytes", "field_admission"}},
      {"unsupported_invariants",
       json::Array{"execution", "signature_validity"}}};
  if (Action == "preview")
    return Preview;
  return publish(Source, *Destination, Input, InputDigest, Changes, Selection,
                 std::move(Preview), Stop);
}

} // namespace

json::Object publishExtracted(StringRef Bytes, StringRef Destination,
                              StopProbe Stop) {
  try {
    if (Destination.empty() || Destination.contains('\0'))
      return failure("invalid_request",
                     "Extraction requires a new output path");
    auto Temp = sys::fs::TempFile::create(Destination + ".tmp-%%%%%%");
    if (!Temp)
      return failure("export_failed", toString(Temp.takeError()));
    auto Cleanup = scope_exit([&] {
      if (!Temp->TmpName.empty())
        consumeError(support::atomic_output::discardTemporaryOutput(*Temp));
    });
    SHA256Stream Expected;
    {
      raw_fd_ostream Stream(Temp->FD, /*shouldClose=*/false);
      auto Written = writeBytes(Stream, Bytes, Stop, Expected);
      Stream.flush();
      if (Stream.has_error()) {
        Written =
            joinErrors(std::move(Written), errorCodeToError(Stream.error()));
        Stream.clear_error();
      }
      if (Written)
        return failure(Stop && Stop() ? "cancelled" : "export_failed",
                       toString(std::move(Written)));
    }
    const auto SHA = toHex(Expected.final(), /*LowerCase=*/true);
    auto Output = snapshot(Temp->TmpName, Temp->FD);
    if (!Output)
      return failure("export_failed", toString(Output.takeError()));
    if (digest((*Output)->getBuffer(), Stop) != SHA)
      return failure("validation_failed",
                     "Extracted bytes failed digest verification");
    if (Stop && Stop())
      return failure("cancelled", "Extraction cancelled");
    std::error_code CleanupWarning;
    auto Published = support::atomic_output::closeAndCommitTemporaryOutput(
        *Temp, Destination, support::atomic_output::OutputMode::CreateNew,
        std::nullopt, &CleanupWarning);
    Cleanup.release();
    if (Published)
      return failure("export_failed", toString(std::move(Published)));
    json::Object Result{{"schema_version", 1},
                        {"status", "ok"},
                        {"published", true},
                        {"output_sha256", SHA},
                        {"bytes_written", Bytes.size()}};
    if (CleanupWarning)
      Result["cleanup_warning"] = CleanupWarning.message();
    return Result;
  } catch (const LoadCancelled &) {
    return failure("cancelled", "Extraction cancelled");
  }
}

json::Object extractNative(const std::filesystem::path &Path,
                           const json::Object &Request, StopProbe Stop) {
  auto File = snapshot(pathToUTF8(Path));
  if (!File)
    return failure("input_unavailable", toString(File.takeError()));
  const StringRef Image = (*File)->getBuffer();
  // A PlayStation picture or sound as a PNG or WAV file: one the media table
  // finds in a file of any kind, a disc image among them, before the disc's
  // own files; or the file's own.
  const bool Scanned = Request.getString("table") == "media";
  if (Scanned || isPlayStationMedia(Image)) {
    const json::Value *Member = Request.get("member");
    if (!Member)
      return failure("invalid_selection",
                     "Choose a picture or sound by its index");
    Expected<std::vector<uint8_t>> Data =
        decodePlayStationMedia(Image, *Member, Scanned);
    if (!Data)
      return failure("invalid_selection", toString(Data.takeError()));
    return publishExtracted(toStringRef(*Data),
                            Request.getString("output").value_or(""), Stop);
  }
  // A disc image's file, by its path or its index in the files table. Only
  // the caller's output path is written, never a name the image gives.
  const bool XboxDisc = xbe::hasXboxDisc(arrayRefFromStringRef(Image));
  if (XboxDisc || iso9660::hasVolumeDescriptor(arrayRefFromStringRef(Image))) {
    const json::Value *Member = Request.get("member");
    if (!Member)
      return failure("invalid_selection",
                     "Choose a disc image's file by its path or its index");
    std::vector<uint8_t> Copy;
    Expected<StringRef> Data = XboxDisc
                                   ? extractXboxDiscFile(Image, *Member)
                                   : extractISO9660File(Image, *Member, Copy);
    if (!Data)
      return failure("invalid_selection", toString(Data.takeError()));
    return publishExtracted(*Data, Request.getString("output").value_or(""),
                            Stop);
  }
  if (img4::isImg4(arrayRefFromStringRef(Image))) {
    const json::Value *Member = Request.get("member");
    if (!Member)
      return failure(
          "invalid_selection",
          "Choose the payload decoded (payload) or as kept (stored)");
    Expected<std::vector<uint8_t>> Data = extractImg4Payload(Image, *Member);
    if (!Data)
      return failure("invalid_selection", toString(Data.takeError()));
    return publishExtracted(toStringRef(*Data),
                            Request.getString("output").value_or(""), Stop);
  }
  if (rpx::hasRPXHeader(arrayRefFromStringRef(Image))) {
    const json::Value *Member = Request.get("member");
    if (!Member)
      return failure("invalid_selection",
                     "Choose a module's section by its name or its index");
    Expected<std::vector<uint8_t>> Data = extractRPXSection(Image, *Member);
    if (!Data)
      return failure("invalid_selection", toString(Data.takeError()));
    return publishExtracted(toStringRef(*Data),
                            Request.getString("output").value_or(""), Stop);
  }
  if (vita::hasVitaHeader(arrayRefFromStringRef(Image))) {
    const json::Value *Member = Request.get("member");
    if (!Member)
      return failure("invalid_selection",
                     "Choose a module's segment by its index");
    Expected<std::vector<uint8_t>> Data = extractVitaSegment(Image, *Member);
    if (!Data)
      return failure("invalid_selection", toString(Data.takeError()));
    return publishExtracted(toStringRef(*Data),
                            Request.getString("output").value_or(""), Stop);
  }
  if (isXAStream(Image)) {
    const json::Value *Member = Request.get("member");
    if (!Member)
      return failure("invalid_selection",
                     "Choose an audio channel by its index");
    Expected<std::vector<uint8_t>> Data = decodeXAChannel(Image, *Member);
    if (!Data)
      return failure("invalid_selection", toString(Data.takeError()));
    return publishExtracted(toStringRef(*Data),
                            Request.getString("output").value_or(""), Stop);
  }
  if (isPlayStationPackage(Image)) {
    const json::Value *Member = Request.get("member");
    if (!Member)
      return failure("invalid_selection",
                     "Choose a package's entry by its name or its index");
    std::vector<uint8_t> Copy;
    Expected<StringRef> Data =
        extractPlayStationPackageFile(Image, *Member, Copy);
    if (!Data)
      return failure("invalid_selection", toString(Data.takeError()));
    return publishExtracted(*Data, Request.getString("output").value_or(""),
                            Stop);
  }
  auto Archive = llvm::object::Archive::create((*File)->getMemBufferRef());
  if (!Archive)
    return failure("unsupported_input", toString(Archive.takeError()));
  auto Selected = selectArchiveMember(**Archive, Request.get("member"), Stop);
  if (!Selected)
    return failure(Stop && Stop() ? "cancelled" : "invalid_selection",
                   toString(Selected.takeError()));
  return publishExtracted(Selected->getBuffer(),
                          Request.getString("output").value_or(""), Stop);
}

json::Object editNative(const std::filesystem::path &Path,
                        const json::Object &Request, StopProbe Stop) {
  try {
    return edit(pathToUTF8(Path), Request, Stop);
  } catch (const LoadCancelled &) {
    return failure("cancelled", "Object editing cancelled");
  }
}

} // namespace neverd::object

//===- EVMInspector.cpp - EVM artifact byte ranges and metadata -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Report creation and runtime evidence without executing either byte array.
//
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/evm/bytecode/EVMBytecode.h"
#include "neverd/evm/bytecode/EVMDecoder.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/LEB128.h"

using namespace llvm;
namespace neverd::object {
namespace {

constexpr size_t kUnixFSChunkBytes = 256 * 1024;

std::string commitment(const std::optional<evm::ContractMetadata> &Metadata,
                       const std::optional<std::string> &CompilerMetadata) {
  if (!Metadata)
    return "absent";
  const auto *Hash = Metadata->sourceHash();
  if (!Hash)
    return "no_commitment";
  const auto &Bytes = Hash->Value.Bytes;
  if (!CompilerMetadata || Hash->Field->ID != evm::MetadataField::IPFS ||
      Bytes.size() != 34 || Bytes[0] != 0x12 || Bytes[1] != 0x20 ||
      CompilerMetadata->size() > kUnixFSChunkBytes)
    return "present_unverified";

  // A single-block UnixFS file uses a PBNode whose Data is the encoded file
  // record. Solidity commits to that node's SHA-256 multihash.
  std::string UnixFS;
  raw_string_ostream File(UnixFS);
  File << char(0x08) << char(0x02);
  if (!CompilerMetadata->empty()) {
    File << char(0x12);
    encodeULEB128(CompilerMetadata->size(), File);
    File << *CompilerMetadata;
  }
  File << char(0x18);
  encodeULEB128(CompilerMetadata->size(), File);
  std::string Node;
  raw_string_ostream PB(Node);
  PB << char(0x0a);
  encodeULEB128(UnixFS.size(), PB);
  PB << UnixFS;
  const auto SHA = sha256(arrayRefFromStringRef(Node));
  return ArrayRef(Bytes).drop_front(2) == ArrayRef(SHA) ? "verified"
                                                        : "mismatch";
}

struct Region {
  StringRef Name;
  ArrayRef<uint8_t> Code;
  std::optional<uint64_t> Physical;
  unsigned Width;
  StringRef Pointer;
};

void encoding(const Region &Region, Field &Row, Report &Out, uint64_t PC,
              uint64_t Size) {
  if (Region.Physical)
    Row.Encoding =
        Out.fileSpan(*Region.Physical + PC * Region.Width, Size * Region.Width);
  Out.target(Row, Coordinate::PC, PC, Size);
  Out.target(Row, Coordinate::Decoded, PC, Size);
}

void regionRows(const Region &Region,
                const std::optional<evm::ContractMetadata> &Metadata,
                StringRef Commitment, evm::Hardfork Fork, Report &Out) {
  const auto Prefix = "evm." + Region.Name.str() + ".";
  if (Out.wants("regions")) {
    Field Row{Prefix + "region", Region.Name.str(), hex(Region.Code.size()),
              Region.Pointer.str()};
    if (Region.Physical)
      Out.storage(Row, *Region.Physical, Region.Code.size() * Region.Width);
    Out.target(Row, Coordinate::Decoded, 0, Region.Code.size());
    const auto Container = evm::classifyBytecodeContainer(Region.Code);
    if (evm::getBytecodeContainerInfo(Container).Disposition !=
        evm::ContainerDisposition::Decodable)
      Row.Status = "unsupported_encoding";
    Out.add(std::move(Row));
  }
  if (Out.wants("metadata") && Metadata) {
    Field Row{Prefix + "metadata", "Compiler Metadata Trailer",
              Commitment.str(),
              "Compiler " + Metadata->compilerVersion() + ". " +
                  Region.Pointer.str()};
    encoding(Region, Row, Out, Metadata->Offset, Metadata->Size);
    Out.add(std::move(Row));
  }
  if (!Out.wants("instructions"))
    return;
  if (evm::getBytecodeContainerInfo(evm::classifyBytecodeContainer(Region.Code))
          .Disposition != evm::ContainerDisposition::Decodable) {
    Out.diagnostic("evm.container_unsupported",
                   "This container exposes no decoded instruction boundaries");
    return;
  }
  const auto Body =
      Metadata ? Region.Code.take_front(Metadata->Offset) : Region.Code;
  for (size_t PC = 0; PC < Body.size() && !Out.stopped();) {
    auto Inst = evm::decodeInstructionAt(Body, PC, Fork, nullptr);
    const auto Size = Inst.NextPC - Inst.PC;
    Field Row{Prefix + "instruction." + hex(Inst.PC), Inst.Info.Name.str(),
              evm::formatImmediate(Inst), Region.Pointer.str()};
    Row.Status = Inst.isActive() && Inst.hasWellFormedImmediate()
                     ? "ok"
                     : evm::opcodeDecodeStatusName(Inst.DecodeStatus).str();
    if (Row.Status == "active")
      Row.Status = evm::immediateDecodeStatusName(Inst.ImmediateStatus).str();
    encoding(Region, Row, Out, Inst.PC, Size);
    Out.add(std::move(Row));
    PC = Inst.NextPC;
  }
}

} // namespace

Error inspectEVM(MemoryBufferRef Buffer, const json::Object &Request,
                 Report &Out) {
  const auto File = Buffer.getBuffer();
  evm::BytecodeLoadOptions Options;
  Options.ExtractRuntime = false;
  Options.StripMetadata = false;
  if (auto Fork = Request.getString("hardfork")) {
    const auto Selected = evm::parseHardfork(*Fork);
    if (!Selected)
      return createStringError(errc::invalid_argument, "Unknown EVM hardfork");
    Options.Fork = *Selected;
  }
  if (auto Contract = Request.getString("contract"))
    Options.ArtifactContract = Contract->str();
  const auto Profile = Request.getString("profile").value_or("");
  if (Profile == "raw")
    Options.Format = evm::BytecodeInputFormat::Raw;
  else if (Profile == "hex")
    Options.Format = evm::BytecodeInputFormat::Hex;
  else if (Profile == "compiler-json")
    Options.Format = evm::BytecodeInputFormat::Artifact;
  else if (!Profile.empty())
    return createStringError(errc::invalid_argument,
                             "Unknown EVM artifact profile");

  Out.Summary["format"] = "evm";
  Out.Summary["architecture"] = "evm";
  Out.Summary["file_kind"] = "program";
  Out.Summary["hardfork"] = evm::hardforkName(Options.Fork);
  Out.tables({{"regions", "Bytecode Regions"},
              {"instructions", "Instructions"},
              {"metadata", "Metadata Trailers"},
              {"annotations", "Local Annotations"}});

  if (Options.Format == evm::BytecodeInputFormat::Artifact ||
      (Options.Format == evm::BytecodeInputFormat::Auto &&
       File.ltrim().starts_with("{"))) {
    auto Artifact = evm::inspectBytecodeArtifact(File, Options,
                                                 Buffer.getBufferIdentifier());
    if (!Artifact)
      return Artifact.takeError();
    Out.Summary["profile"] = "compiler-json";
    Out.Summary["contract"] = Artifact->Contract;
    json::Array Invariants;
    for (const auto &Data : Artifact->Regions) {
      if (Out.stopped())
        return Error::success();
      const Region View{Data.Runtime ? "runtime" : "creation", Data.Code,
                        Data.FileOffset, 2, Data.JSONPointer};
      const auto Metadata = evm::findContractMetadata(View.Code);
      const auto Status = commitment(Metadata, Artifact->CompilerMetadata);
      Invariants.push_back(json::Object{
          {"region", View.Name},
          {"json_pointer", Data.JSONPointer},
          {"size", hex(View.Code.size())},
          {"commitment", Status},
          {"sha256", toHex(sha256(View.Code), /*LowerCase=*/true)}});
      regionRows(View, Metadata, Status, Options.Fork, Out);
    }
    Out.Summary["evm_invariants"] = std::move(Invariants);
    if (Out.wants("annotations") && Artifact->Annotation) {
      const auto &[At, Text] = *Artifact->Annotation;
      Field Row{"evm.annotation.label", "Label", Text,
                "NeverD local annotation outside compiler metadata"};
      Row.Encoding = Out.fileSpan(At, Text.size());
      Row.Editable = !Text.empty();
      Out.add(std::move(Row));
    }
    return Error::success();
  }

  auto Loaded =
      evm::decodeBytecodeInput(File, Buffer.getBufferIdentifier(), Options);
  if (!Loaded)
    return Loaded.takeError();
  if (Loaded->Source == evm::BytecodeSourceKind::Artifact)
    return createStringError(
        errc::invalid_argument,
        "Expected a compiler artifact with a JSON object root");
  const bool Raw = Loaded->Source == evm::BytecodeSourceKind::Raw;
  Out.Summary["profile"] = Raw ? "raw" : "hex";
  std::optional<uint64_t> FileOffset;
  if (Raw)
    FileOffset = 0;
  else {
    auto Text = File.trim();
    (void)(Text.consume_front("0x") || Text.consume_front("0X"));
    if (Text.size() == 2 * Loaded->Original.size())
      FileOffset = Text.data() - File.data();
  }
  const Region View{"input", Loaded->Original, FileOffset, Raw ? 1u : 2u, ""};
  const auto Status = commitment(Loaded->InputMetadata, std::nullopt);
  Out.Summary["commitment"] = Status;
  regionRows(View, Loaded->InputMetadata, Status, Options.Fork, Out);
  return Error::success();
}

} // namespace neverd::object

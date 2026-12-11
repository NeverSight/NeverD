//===- EVMBytecodeDecode.cpp - EVM hex and artifact decoding -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "EVMBytecodeDetail.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::evm::detail {
namespace {

inline constexpr llvm::StringLiteral kArtifactObjectKey = "object";
inline constexpr llvm::StringLiteral kArtifactEVMKey = "evm";
inline constexpr llvm::StringLiteral kArtifactContractsKey = "contracts";
inline constexpr llvm::StringLiteral kArtifactDeployedBytecodeKey =
    "deployedBytecode";
inline constexpr llvm::StringLiteral kArtifactRuntimeBytecodeKey =
    "runtimeBytecode";
inline constexpr llvm::StringLiteral kArtifactBytecodeKey = "bytecode";

std::optional<llvm::StringRef> bytecodeObject(const llvm::json::Value *Value) {
  if (!Value)
    return std::nullopt;
  if (auto Text = Value->getAsString())
    return Text;
  if (const auto *Object = Value->getAsObject())
    return Object->getString(kArtifactObjectKey);
  return std::nullopt;
}

struct ArtifactCandidate {
  std::string Contract;
  std::optional<llvm::StringRef> Creation, Runtime, Metadata;
  llvm::StringRef RuntimeKey;
  llvm::SmallVector<llvm::StringRef, 6> Path;
  bool Nested = false;
  bool CreationObject = false;
  bool RuntimeObject = false;
};

void appendContractCandidate(std::vector<ArtifactCandidate> &Candidates,
                             llvm::StringRef Contract,
                             const llvm::json::Object &Object,
                             llvm::ArrayRef<llvm::StringRef> Path = {}) {
  const llvm::json::Object *EVM = Object.getObject(kArtifactEVMKey);
  const llvm::json::Object &Container = EVM ? *EVM : Object;
  auto Creation = bytecodeObject(Container.get(kArtifactBytecodeKey));
  llvm::StringRef RuntimeKey = kArtifactDeployedBytecodeKey;
  auto Runtime = bytecodeObject(Container.get(RuntimeKey));
  if (!Runtime) {
    RuntimeKey = kArtifactRuntimeBytecodeKey;
    Runtime = bytecodeObject(Container.get(RuntimeKey));
  }
  if (!Creation && !Runtime)
    return;
  ArtifactCandidate Candidate;
  Candidate.Contract = Contract.str();
  Candidate.Creation = Creation;
  Candidate.Runtime = Runtime;
  Candidate.Metadata = Object.getString("metadata");
  Candidate.RuntimeKey = RuntimeKey;
  Candidate.Path.append(Path.begin(), Path.end());
  Candidate.Nested = EVM;
  Candidate.CreationObject = Container.getObject(kArtifactBytecodeKey);
  Candidate.RuntimeObject = Container.getObject(RuntimeKey);
  Candidates.push_back(std::move(Candidate));
}

llvm::Expected<ArtifactCandidate>
selectArtifactBytecode(const llvm::json::Value &Root,
                       const BytecodeLoadOptions &Options,
                       llvm::StringRef SourceName) {
  const auto *RootObject = Root.getAsObject();
  if (!RootObject)
    return inputError(SourceName, "artifact root must be a JSON object");

  std::vector<ArtifactCandidate> Candidates;
  appendContractCandidate(Candidates, "", *RootObject);

  if (const auto *Contracts = RootObject->getObject(kArtifactContractsKey)) {
    for (const auto &FileEntry : *Contracts) {
      const auto *FileContracts = FileEntry.second.getAsObject();
      if (!FileContracts)
        continue;
      for (const auto &ContractEntry : *FileContracts) {
        const auto *ContractObject = ContractEntry.second.getAsObject();
        if (!ContractObject)
          continue;
        std::string Qualified = llvm::StringRef(FileEntry.first).str() + ":" +
                                llvm::StringRef(ContractEntry.first).str();
        appendContractCandidate(
            Candidates, Qualified, *ContractObject,
            {kArtifactContractsKey, FileEntry.first, ContractEntry.first});
      }
    }
  }

  if (Candidates.empty())
    return inputError(SourceName,
                      "artifact contains no bytecode or deployed bytecode");

  if (!Options.ArtifactContract.empty()) {
    llvm::StringRef Selector(Options.ArtifactContract);
    const std::string ContractSuffix = ":" + Selector.str();
    const ArtifactCandidate *Match = nullptr;
    for (const auto &Candidate : Candidates) {
      llvm::StringRef Qualified(Candidate.Contract);
      if (Qualified != Selector && !Qualified.ends_with(ContractSuffix))
        continue;
      if (Match)
        return inputError(SourceName,
                          "contract selector '" + Selector +
                              "' is ambiguous; use path/File.sol:Contract");
      Match = &Candidate;
    }
    if (Match)
      return *Match;
    return inputError(SourceName,
                      "contract '" + Selector + "' is not present in artifact");
  }

  if (Candidates.size() != 1)
    return inputError(
        SourceName,
        "artifact contains multiple contracts; select one explicitly");
  return Candidates.front();
}

// This lexical pass only locates tokens in already parsed JSON. It uses the
// parsed key spelling and the last occurrence, matching LLVM's object reader.
size_t afterString(llvm::StringRef Text, size_t At) {
  for (++At; At < Text.size(); ++At) {
    if (Text[At] == '"')
      return At + 1;
    if (Text[At] == '\\')
      ++At;
  }
  return Text.size();
}

size_t valueEnd(llvm::StringRef Text, size_t At) {
  if (Text[At] == '"')
    return afterString(Text, At);
  if (Text[At] != '[' && Text[At] != '{')
    return Text.find_first_of(",}] \t\r\n", At);
  size_t Depth = 1;
  for (++At; At < Text.size(); ++At) {
    if (Text[At] == '"')
      At = afterString(Text, At) - 1;
    else if (Text[At] == '[' || Text[At] == '{')
      ++Depth;
    else if ((Text[At] == ']' || Text[At] == '}') && --Depth == 0)
      return At + 1;
  }
  return Text.size();
}

std::optional<llvm::StringRef> findToken(llvm::StringRef Text,
                                         llvm::ArrayRef<llvm::StringRef> Path) {
  for (const auto Key : Path) {
    Text = Text.ltrim();
    if (!Text.starts_with("{"))
      return std::nullopt;
    size_t At = 1;
    std::optional<llvm::StringRef> Last;
    while ((At = Text.find_first_not_of(" \t\r\n", At)) != Text.npos &&
           Text[At] == '"') {
      const auto KeyEnd = afterString(Text, At);
      auto Decoded = llvm::json::parse(Text.slice(At, KeyEnd));
      const auto Colon = Text.find(':', KeyEnd);
      if (Colon == Text.npos)
        return std::nullopt;
      const auto Begin = Text.find_first_not_of(" \t\r\n", Colon + 1);
      if (Begin == Text.npos)
        return std::nullopt;
      const auto End = valueEnd(Text, Begin);
      if (Decoded) {
        if (Decoded->getAsString() == Key)
          Last = Text.slice(Begin, End);
      } else {
        llvm::consumeError(Decoded.takeError());
      }
      At = Text.find_first_not_of(" \t\r\n", End);
      if (At == Text.npos || Text[At] != ',')
        break;
      ++At;
    }
    if (!Last)
      return std::nullopt;
    Text = *Last;
  }
  return Text;
}

std::string tokenPointer(llvm::ArrayRef<llvm::StringRef> Path) {
  std::string Result;
  for (const auto Key : Path) {
    Result += '/';
    for (const auto C : Key)
      if (C == '~')
        Result += "~0";
      else if (C == '/')
        Result += "~1";
      else
        Result += C;
  }
  return Result;
}

std::optional<llvm::StringRef>
contiguousString(llvm::StringRef Content, llvm::ArrayRef<llvm::StringRef> Path,
                 llvm::StringRef Decoded) {
  auto Token = findToken(Content, Path);
  if (!Token || !Token->consume_front("\"") || !Token->consume_back("\"") ||
      *Token != Decoded)
    return std::nullopt;
  return Token;
}

} // namespace

llvm::Expected<std::vector<uint8_t>>
decodeHexBytecode(llvm::StringRef Content, llvm::StringRef SourceName) {
  std::string Compact;
  Compact.reserve(Content.size());
  for (char C : Content)
    if (!llvm::isSpace(C))
      Compact.push_back(C);

  llvm::StringRef Text(Compact);
  const bool HasExplicitPrefix =
      Text.consume_front("0x") || Text.consume_front("0X");
  if (Text.empty() && !HasExplicitPrefix)
    return inputError(SourceName, "empty bytecode");
  if (Text.contains("__") || Text.contains('$'))
    return inputError(SourceName, "unresolved library placeholder in bytecode");
  static_assert(kHexDigitsPerByte == 2);
  if (Text.size() % kHexDigitsPerByte != 0)
    return inputError(SourceName, "hex bytecode has an odd number of digits");

  std::vector<uint8_t> Result;
  Result.reserve(Text.size() / kHexDigitsPerByte);
  for (size_t I = 0; I < Text.size(); I += kHexDigitsPerByte) {
    uint8_t Byte = 0;
    if (!llvm::tryGetHexFromNibbles(Text[I], Text[I + 1], Byte))
      return inputError(SourceName, "invalid hexadecimal digit at offset " +
                                        llvm::Twine(I));
    Result.push_back(Byte);
  }
  return Result;
}

llvm::Expected<DecodedArtifact>
decodeArtifactBytecode(llvm::StringRef Content,
                       const BytecodeLoadOptions &Options,
                       llvm::StringRef SourceName) {
  auto Parsed = llvm::json::parse(Content);
  if (!Parsed)
    return inputError(SourceName,
                      "invalid compiler artifact: " +
                          llvm::Twine(llvm::toString(Parsed.takeError())));
  auto Candidate = selectArtifactBytecode(*Parsed, Options, SourceName);
  if (!Candidate)
    return Candidate.takeError();
  // solc represents an interface or abstract contract's explicitly present
  // runtime as an empty object string. Field presence makes that different
  // from a missing standalone hex input; whitespace is still malformed.
  const bool Runtime = Candidate->Runtime.has_value();
  const auto Text = Runtime ? *Candidate->Runtime : *Candidate->Creation;
  if (Text.empty())
    return DecodedArtifact{{}, Runtime};
  auto Code = decodeHexBytecode(Text, SourceName);
  if (!Code)
    return Code.takeError();
  return DecodedArtifact{std::move(*Code), Runtime};
}

} // namespace neverd::evm::detail
namespace neverd::evm {

llvm::Expected<BytecodeArtifact>
inspectBytecodeArtifact(llvm::StringRef Content,
                        const BytecodeLoadOptions &Options,
                        llvm::StringRef SourceName) {
  auto Root = llvm::json::parse(Content);
  if (!Root)
    return Root.takeError();
  auto Selected = detail::selectArtifactBytecode(*Root, Options, SourceName);
  if (!Selected)
    return Selected.takeError();

  BytecodeArtifact Result;
  Result.Contract = Selected->Contract;
  if (Selected->Metadata)
    Result.CompilerMetadata = Selected->Metadata->str();
  const auto append = [&](bool Runtime, llvm::StringRef Text) -> llvm::Error {
    SerializedBytecodeRegion Region;
    Region.Runtime = Runtime;
    if (!Text.empty()) {
      auto Code = detail::decodeHexBytecode(Text, SourceName);
      if (!Code)
        return Code.takeError();
      Region.Code = std::move(*Code);
    }
    auto Path = Selected->Path;
    if (Selected->Nested)
      Path.push_back(detail::kArtifactEVMKey);
    Path.push_back(Runtime ? Selected->RuntimeKey
                           : llvm::StringRef(detail::kArtifactBytecodeKey));
    if (Runtime ? Selected->RuntimeObject : Selected->CreationObject)
      Path.push_back(detail::kArtifactObjectKey);
    Region.JSONPointer = detail::tokenPointer(Path);
    if (auto Encoded = detail::contiguousString(Content, Path, Text)) {
      (void)(Encoded->consume_front("0x") || Encoded->consume_front("0X"));
      if (Encoded->size() == Region.Code.size() * kHexDigitsPerByte)
        Region.FileOffset = Encoded->data() - Content.data();
    }
    Result.Regions.push_back(std::move(Region));
    return llvm::Error::success();
  };
  if (Selected->Creation)
    if (auto Issue = append(false, *Selected->Creation))
      return std::move(Issue);
  if (Selected->Runtime)
    if (auto Issue = append(true, *Selected->Runtime))
      return std::move(Issue);
  if (auto *Labels = Root->getAsObject()->getObject("neverd_annotations")) {
    if (auto Label = Labels->getString("label"))
      if (auto Bytes = detail::contiguousString(
              Content, {"neverd_annotations", "label"}, *Label))
        Result.Annotation =
            std::make_pair(Bytes->data() - Content.data(), Label->str());
  }
  return Result;
}

} // namespace neverd::evm

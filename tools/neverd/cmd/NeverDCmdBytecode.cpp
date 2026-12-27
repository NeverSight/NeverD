//===- NeverDCmdBytecode.cpp - External-profile source recovery -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Read the requested contracts, then use the shared bytecode recovery API.

#include "../NeverDCLI.h"
#include "../ResourceLimits.h"

#include "llvm/Support/Errc.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>

namespace neverd::cli {
namespace {
llvm::Error invalid(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::errc::invalid_argument, Message);
}

llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> read(llvm::StringRef Path) {
  auto Buffer = llvm::MemoryBuffer::getFile(Path);
  if (!Buffer)
    return llvm::errorCodeToError(Buffer.getError());
  if ((*Buffer)->getBufferSize() > limits::cli::kBytecodeMaxInputBytes)
    return invalid("input exceeds the 64 MiB limit");
  return std::move(*Buffer);
}

llvm::Expected<bool> run() {
  if (BytecodeOptimize && (!LlvmRoute || BytecodeCheck))
    return invalid("--optimize requires --llvm source emission");
  llvm::json::Object Request{
      {"schemaVersion", 1},
      {"base", BytecodeBase.getValue()},
      {"output", BytecodeCheck ? "check" : (LlvmRoute ? "llvmc" : "highc")},
      {"optimize", BytecodeOptimize.getValue()},
      {"with_context", BytecodeWithContext.getValue()},
      {"unaligned_pointers", BytecodeUnalignedPointers.getValue()}};
  for (const auto &Field :
       {std::pair{"profile", BytecodeProfilePath.getValue()},
        std::pair{"functions", BytecodeFunctionsPath.getValue()},
        std::pair{"bindings", BytecodeBindingsPath.getValue()},
        std::pair{"observations", BytecodeObservationsPath.getValue()},
        std::pair{"source_contracts",
                  BytecodeSourceContractsPath.getValue()}}) {
    if ((Field.first == llvm::StringRef("bindings") ||
         Field.first == llvm::StringRef("observations") ||
         Field.first == llvm::StringRef("source_contracts")) &&
        Field.second.empty())
      continue;
    auto Buffer = read(Field.second);
    if (!Buffer)
      return Buffer.takeError();
    auto JSON = llvm::json::parse((*Buffer)->getBuffer());
    if (!JSON)
      return JSON.takeError();
    Request[Field.first] = std::move(*JSON);
  }
  auto Code = read(InputFile);
  if (!Code)
    return Code.takeError();
  auto Bytes = (*Code)->getBuffer();
  std::string RequestText;
  llvm::raw_string_ostream(RequestText)
      << llvm::json::Value(std::move(Request));
  using Owned = std::unique_ptr<const char, decltype(&neverd_free_string)>;
  Owned Raw(neverd_bytecode_recover_json_v1(
                reinterpret_cast<const unsigned char *>(Bytes.data()),
                Bytes.size(), RequestText.data(), RequestText.size()),
            neverd_free_string);
  if (!Raw)
    return invalid("bytecode recovery could not allocate its result");
  auto Parsed = llvm::json::parse(Raw.get());
  if (!Parsed)
    return Parsed.takeError();
  const auto *Result = Parsed->getAsObject();
  if (!Result || Result->getInteger("schemaVersion") != 1)
    return invalid("invalid bytecode recovery response");
  if (Result->getBoolean("ok") != true)
    return invalid(
        Result->getString("error").value_or("bytecode recovery failed"));
  llvm::errs() << "Decoded " << *Result->getInteger("functions")
               << " functions, " << *Result->getInteger("blocks") << " blocks, "
               << *Result->getInteger("decoded_bytes") << " reachable bytes of "
               << Bytes.size() << " input bytes\n";
  if (JsonOutput)
    return writeCommandOutput(OutputFile, [&](llvm::raw_ostream &OS) {
      OS << Raw.get() << '\n';
      return true;
    });
  if (BytecodeCheck)
    return true;
  auto Source = Result->getString("source");
  if (!Source)
    return invalid("bytecode recovery returned no source");
  return writeCommandOutput(OutputFile, *Source);
}
} // namespace

int runBytecodeRecovery() {
  try {
    auto Result = run();
    if (!Result) {
      llvm::errs() << llvm::toString(Result.takeError()) << '\n';
      return 1;
    }
    return *Result ? 0 : 1;
  } catch (const std::exception &Error) {
    llvm::errs() << "bytecode source conversion failed: " << Error.what()
                 << '\n';
    return 1;
  }
}
} // namespace neverd::cli

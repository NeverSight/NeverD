//===- COFFLoadBuffer.cpp - PE/COFF input loading -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Coordinates input hashing with parsing. Keep native threading headers in
/// this translation unit because the Windows SDK defines LLVM COFF names as
/// preprocessor macros.
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/support/Limits.h"
#include "neverd/support/Parallel.h"
#include "neverd/support/SHA256.h"

#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Support/MemoryBuffer.h"

#include <future>

namespace neverd {

llvm::Expected<BinaryImage>
COFFLoader::load(const std::filesystem::path &Path) {
  auto BufOrErr = readFileBuffer(Path, BinaryFormat::COFF, Progress);
  if (!BufOrErr)
    return BufOrErr.takeError();
  return loadBuffer((*BufOrErr)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
COFFLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  BinaryImage Img;
  const auto Bytes = llvm::arrayRefFromStringRef(Buffer.getBuffer());
  const bool CopyRaw = RestrictFunctionEntries.empty();
  std::future<decltype(sha256(Bytes))> PendingDigest;
  if (!CopyRaw && !Progress.Stop &&
      Bytes.size() > limits::support::kLoadByteCheckpointBytes &&
      workerThreadCount() > 1 &&
      llvm::identify_magic(Buffer.getBuffer()) ==
          llvm::file_magic::pecoff_executable) {
    Img.Format = BinaryFormat::COFF;
    Progress.report("hash", 0, Bytes.size());
    // The restricted parser and digest read the same immutable buffer. Keep
    // progress on the caller and join before the borrowed bytes can expire,
    // including on any parser error. Cancellable loads keep hash checkpoints.
    PendingDigest = std::async([Bytes] { return sha256(Bytes); });
  } else {
    initializeImage(Buffer, Img, BinaryFormat::COFF, CopyRaw, Progress);
  }
  if (auto Err = parseImage(Buffer, Img))
    return std::move(Err);
  if (PendingDigest.valid()) {
    Img.InputFileSHA256 = PendingDigest.get();
    Progress.report("hash", Bytes.size(), Bytes.size());
  }
  return Img;
}

} // namespace neverd

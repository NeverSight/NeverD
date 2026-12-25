//===- Sha256.cpp - Update wrappers around shared checksum helpers --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"
#include "neverd/update/Update.h"

namespace neverd::update {

std::string sha256Hex(std::string_view Bytes) {
  return support::sha256Hex(Bytes);
}

std::optional<std::string> sha256File(std::string_view Path) {
  const auto Digest = support::sha256FileHex(neverd::pathFromUTF8(Path));
  if (Digest.empty())
    return std::nullopt;
  return Digest;
}

std::optional<std::string> sha256FromSums(std::string_view Sums,
                                          std::string_view FileName) {
  return support::sha256FromSums(Sums, FileName);
}

} // namespace neverd::update

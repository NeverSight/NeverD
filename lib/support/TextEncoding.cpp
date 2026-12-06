//===- TextEncoding.cpp - External text normalization --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Shared valid-prefix scanning and byte-preserving UTF-8 repair.
///
//===----------------------------------------------------------------------===//

#include "neverd/support/TextEncoding.h"

#include "neverd/support/ByteScan.h"
#include "neverd/support/Limits.h"

#include "llvm/Support/ConvertUTF.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace neverd {
namespace {

/// How many bytes \p Text starts with that are below 0x80: each is a whole
/// UTF-8 character, as the names an image holds nearly always are.
size_t asciiPrefix(llvm::StringRef Text) {
  constexpr uint64_t HighBits = 0x8080808080808080ULL;
  size_t Offset = 0;
  for (; Offset + sizeof(uint64_t) <= Text.size(); Offset += sizeof(uint64_t)) {
    uint64_t Word;
    std::memcpy(&Word, Text.data() + Offset, sizeof(Word));
    if (Word & HighBits)
      break;
  }
  while (Offset < Text.size() && !(static_cast<uint8_t>(Text[Offset]) & 0x80))
    ++Offset;
  return Offset;
}

size_t validUTF8Prefix(llvm::StringRef Text) {
  const size_t ASCII = asciiPrefix(Text);
  if (ASCII == Text.size())
    return Text.size();
  if (Text.size() >= ::neverd::limits::support::
                         kTextEncodingEscapeInvalidUTF8TextSizeLimit &&
      knownValidUTF8({Text.data(), Text.size()}))
    return Text.size();
  const auto *Begin = reinterpret_cast<const llvm::UTF8 *>(Text.bytes_begin());
  const auto *Cursor = Begin + ASCII;
  const auto *End = reinterpret_cast<const llvm::UTF8 *>(Text.bytes_end());
  while (Cursor != End) {
    const unsigned SequenceSize = llvm::getUTF8SequenceSize(Cursor, End);
    if (!SequenceSize)
      return Cursor - Begin;
    Cursor += SequenceSize;
  }
  return Text.size();
}

std::string escapeFromOffset(llvm::StringRef Text, size_t Prefix) {
  static constexpr char Hex[] = "0123456789ABCDEF";
  const auto *Cursor =
      reinterpret_cast<const llvm::UTF8 *>(Text.bytes_begin()) + Prefix;
  const auto *End = reinterpret_cast<const llvm::UTF8 *>(Text.bytes_end());

  std::string Result;
  Result.reserve(Text.size());
  Result.append(Text.data(), Prefix);
  while (Cursor != End) {
    unsigned SequenceSize = llvm::getUTF8SequenceSize(Cursor, End);
    if (SequenceSize != 0) {
      Result.append(reinterpret_cast<const char *>(Cursor), SequenceSize);
      Cursor += SequenceSize;
      continue;
    }

    const uint8_t Byte = *Cursor++;
    Result.push_back('\\');
    Result.push_back('x');
    Result.push_back(Hex[Byte >> 4]);
    Result.push_back(Hex[Byte & 0x0f]);
  }
  return Result;
}

} // namespace

std::string escapeInvalidUTF8(llvm::StringRef Text) {
  const size_t Prefix = validUTF8Prefix(Text);
  return Prefix == Text.size() ? Text.str() : escapeFromOffset(Text, Prefix);
}

void escapeInvalidUTF8InPlace(std::string &Text) {
  const size_t Prefix = validUTF8Prefix(Text);
  if (Prefix != Text.size())
    Text = escapeFromOffset(Text, Prefix);
}

} // namespace neverd

//===- Img4.h - Apple's Image4 containers -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Apple's Image4 containers, the DER its boot chain verifies: an IM4P
/// payload (its four-character type, description, payload, keybags of an
/// encrypted payload, compression information and payload properties), an
/// IM4M manifest (its MANP properties and each image's properties), an IM4R
/// restore info, and the IMG4 file that holds a payload with its manifest.
/// A payload decodes as it is kept: plain, in the LZSS of a "complzss"
/// header, or as an LZFSE stream. The loader reads a payload that is a
/// Mach-O image, as a kernel cache is, through the Mach-O loader.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_APPLE_IMG4_H
#define NEVERD_LOADER_APPLE_IMG4_H

#include "neverd/loader/Archive/MemberChoice.h"
#include "neverd/loader/Loader.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::img4 {

/// A property of a manifest, a payload or restore info: its four-character
/// name and its value, an integer, bytes, text or a truth value.
struct Property {
  std::string Name;
  enum Kind : uint8_t { Integer, Bytes, Text, Boolean, Other } Type = Other;
  uint64_t Number = 0;
  std::vector<uint8_t> Data;
  std::string Value() const;
};

/// A keybag of an encrypted payload: production (1) or development (2), and
/// the initialization vector and key it wraps.
struct Keybag {
  uint64_t Type = 0;
  std::vector<uint8_t> IV, Key;
};

enum class Compression : uint8_t { None, LZSS, LZFSE };

struct Payload {
  std::string Type, Description;
  /// The payload as the file keeps it, and where it starts in the file.
  llvm::ArrayRef<uint8_t> Data;
  uint64_t DataOffset = 0;
  std::vector<Keybag> Keybags;
  /// The size compression information gives the decoded payload.
  std::optional<uint64_t> DecodedSize;
  std::vector<Property> Properties;

  bool encrypted() const { return !Keybags.empty(); }
  Compression compression() const;
};

struct Manifest {
  uint64_t Version = 0;
  std::vector<Property> ManifestProperties;
  /// Each image the manifest describes, by its four-character name.
  std::vector<std::pair<std::string, std::vector<Property>>> Images;
  bool Signed = false;
};

/// An IMG4 file, or an IM4P, IM4M or IM4R on its own.
struct Container {
  enum Kind : uint8_t { IMG4, IM4P, IM4M, IM4R } Type = IM4P;
  std::optional<Payload> Image;
  std::optional<Manifest> Signature;
  std::vector<Property> RestoreInfo;
};

/// Whether \p Bytes start an IMG4, IM4P, IM4M or IM4R: a SEQUENCE whose
/// first element is that name.
bool isImg4(llvm::ArrayRef<uint8_t> Bytes);

/// The container \p Bytes hold, which it refers into; an error for DER that
/// is malformed or nests past the depth limit, or for bytes past its end.
llvm::Expected<Container> read(llvm::ArrayRef<uint8_t> Bytes);

/// The payload decoded, at most \p MaxBytes of it: an error for an
/// encrypted payload, whose keys this reader does not hold, and for one
/// that does not decode to the size its header or compression information
/// gives.
llvm::Expected<std::vector<uint8_t>> decode(const Payload &P,
                                            uint64_t MaxBytes);

/// Load the payload of an IMG4 or IM4P file that is a Mach-O image, as a
/// kernel cache is, as the Mach-O loader loads it; the image a file set
/// names by setMember.
class Img4Loader final : public Loader {
public:
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;
  void setMember(archive::MemberChoice Choice) { Member = std::move(Choice); }

private:
  archive::MemberChoice Member;
};

} // namespace neverd::img4

#endif // NEVERD_LOADER_APPLE_IMG4_H

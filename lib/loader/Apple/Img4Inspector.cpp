//===- Img4Inspector.cpp - Object Inspector report of Image4 files --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// An Image4 container for the Object Inspector: its payload (type,
/// description, size, how it is kept and what it decodes to, and its
/// payload properties), the keybags of an encrypted payload, the manifest's
/// properties and each image's, and the restore info; and the payload for
/// extraction, decoded or as the file keeps it.
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"

#include "neverd/loader/Apple/Img4.h"
#include "neverd/loader/Limits.h"
#include "neverd/object/Limits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <string>
#include <vector>

using namespace llvm;

namespace neverd::object {
namespace {

Error failed(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

// Text a field shows, at most the field limit's bytes of it.
std::string fieldTextOf(StringRef Text) {
  return Text.take_front(object::limits::kMaxFieldBytes).str();
}

StringRef profileOf(img4::Container::Kind K) {
  switch (K) {
  case img4::Container::IMG4:
    return "img4";
  case img4::Container::IM4P:
    return "im4p";
  case img4::Container::IM4M:
    return "im4m";
  case img4::Container::IM4R:
    return "im4r";
  }
  return "";
}

std::string compressionText(const img4::Payload &P) {
  if (P.encrypted())
    return "encrypted";
  switch (P.compression()) {
  case img4::Compression::LZSS:
    return "LZSS (complzss)";
  case img4::Compression::LZFSE:
    return "LZFSE";
  case img4::Compression::None:
    break;
  }
  return "none";
}

// The size the payload says it decodes to, where it says one.
std::optional<uint64_t> statedSize(const img4::Payload &P) {
  if (P.DecodedSize)
    return P.DecodedSize;
  if (!P.encrypted() && P.compression() == img4::Compression::LZSS &&
      P.Data.size() >= 16)
    return support::endian::read32be(P.Data.data() + 12);
  return std::nullopt;
}

void addProperties(StringRef Prefix, StringRef Group,
                   const std::vector<img4::Property> &Props, Report &Out) {
  uint64_t Index = 0;
  for (const img4::Property &P : Props) {
    Field Row{(Prefix + std::to_string(Index++)).str(),
              Group.empty() ? P.Name : (Group + "/" + P.Name).str(),
              fieldTextOf(P.Value()),
              P.Type == img4::Property::Integer   ? "Integer"
              : P.Type == img4::Property::Boolean ? "Truth value"
              : P.Type == img4::Property::Text    ? "Text"
                                                  : "Bytes"};
    if (P.Type == img4::Property::Integer)
      Row.NumericValue = P.Number;
    Out.add(std::move(Row));
  }
}

} // namespace

Error inspectImg4(StringRef File, Report &Out) {
  Expected<img4::Container> C = img4::read(arrayRefFromStringRef(File));
  if (!C)
    return C.takeError();
  Out.Summary["format"] = "img4";
  Out.Summary["profile"] = profileOf(C->Type);
  Out.Summary["file_kind"] = "container";
  if (C->Image)
    Out.Summary["payload_type"] = C->Image->Type;
  Out.tables({{"payload", "Payload"},
              {"keybags", "Keybags"},
              {"manifest", "Manifest"},
              {"restore", "Restore Info"}});
  if (Out.wants("payload") && C->Image) {
    const img4::Payload &P = *C->Image;
    Out.add({"img4.payload.type", "type", P.Type, "Payload type"});
    Out.add({"img4.payload.description", "description",
             fieldTextOf(P.Description), "Payload description"});
    Field Data{"img4.payload.data", "payload", hex(P.Data.size()),
               "Payload as the file keeps it, " + compressionText(P)};
    Data.Encoding = Out.fileSpan(P.DataOffset, P.Data.size());
    Data.Evidence =
        json::Object{{"extract_member", P.encrypted() ? "stored" : "payload"}};
    Out.add(std::move(Data));
    if (std::optional<uint64_t> Size = statedSize(P))
      Out.add({"img4.payload.decoded_size", "decoded size", hex(*Size),
               "Size the payload decodes to"});
    addProperties("img4.payload.property.", "PAYP", P.Properties, Out);
  }
  if (Out.wants("keybags") && C->Image) {
    uint64_t Index = 0;
    for (const img4::Keybag &K : C->Image->Keybags)
      Out.add({"img4.keybag." + std::to_string(Index++),
               K.Type == 1   ? "production"
               : K.Type == 2 ? "development"
                             : "type " + std::to_string(K.Type),
               toHex(K.IV, /*LowerCase=*/true) + ":" +
                   toHex(K.Key, /*LowerCase=*/true),
               "Keybag: the IV and the key it wraps"});
  }
  if (Out.wants("manifest") && C->Signature) {
    const img4::Manifest &M = *C->Signature;
    Out.add({"img4.manifest.version", "version", hex(M.Version),
             M.Signed ? "Manifest version, signed" : "Manifest version"});
    addProperties("img4.manifest.manp.", "MANP", M.ManifestProperties, Out);
    uint64_t Image = 0;
    for (const auto &[Name, Props] : M.Images)
      addProperties(
          ("img4.manifest.image." + std::to_string(Image++) + ".").c_str(),
          Name, Props, Out);
  }
  if (Out.wants("restore"))
    addProperties("img4.restore.", "IM4R", C->RestoreInfo, Out);
  return Error::success();
}

Expected<std::vector<uint8_t>> extractImg4Payload(StringRef File,
                                                  const json::Value &Member) {
  Expected<img4::Container> C = img4::read(arrayRefFromStringRef(File));
  if (!C)
    return C.takeError();
  if (!C->Image)
    return failed("The container holds no payload");
  const std::optional<StringRef> Name = Member.getAsString();
  const std::optional<int64_t> Index = Member.getAsInteger();
  if (Name == "stored")
    return std::vector<uint8_t>(C->Image->Data.begin(), C->Image->Data.end());
  if (Name != "payload" && Index != 0)
    return failed("Choose the payload decoded (payload or 0) or as the file "
                  "keeps it (stored)");
  return img4::decode(*C->Image,
                      ::neverd::limits::loader::kMaxImg4PayloadBytes);
}

} // namespace neverd::object

//===- Img4.cpp - Apple's Image4 containers -------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The DER of Image4 containers, as PyIMG4 (pyimg4/parser.py) reads it: an
/// IM4P is a SEQUENCE of "IM4P", its type, its description and its payload,
/// then an OCTET STRING of keybags, a SEQUENCE of compression information
/// (1 and the decoded size) and a [0] of payload properties ("PAYP"), each
/// optional; an IM4M is "IM4M", a version, a SET holding the MANB property
/// of the MANP properties and each image's, then a signature and
/// certificates; an IM4R is "IM4R" and a SET of properties; an IMG4 is
/// "IMG4", an IM4P, [0] an IM4M and [1] an IM4R. A property is a private
/// tag whose number spells its four-character name, around a SEQUENCE of
/// that name and its value. A "complzss" payload is a header of 0x180
/// bytes (its magic, the Adler-32 and size of the decoded payload and the
/// size of the LZSS that follows) then the LZSS.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Apple/Img4.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/MachO/MachOLoader.h"
#include "neverd/loader/ObjectFileUtils.h"
#include "neverd/support/AppleCompression.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Support/Endian.h"

#include <cstring>

namespace neverd::img4 {
namespace {

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "Image4: " + Message);
}

// Universal tags.
constexpr uint64_t kBoolean = 1, kInteger = 2, kOctetString = 4,
                   kUTF8String = 12, kSequence = 16, kSet = 17, kIA5String = 22;
constexpr uint8_t kUniversal = 0, kContext = 2, kPrivate = 3;

/// One DER element: its class, whether it is constructed, its tag number
/// and its contents, and where those start in the file.
struct Element {
  uint8_t Class = 0;
  bool Constructed = false;
  uint64_t Tag = 0;
  llvm::ArrayRef<uint8_t> Contents;
  uint64_t Offset = 0;

  bool is(uint8_t C, uint64_t T) const { return Class == C && Tag == T; }
  bool universal(uint64_t T) const { return is(kUniversal, T); }
};

/// The element at \p At of \p In, whose bytes start at \p Base of the file;
/// \p At moves past it.
llvm::Expected<Element> element(llvm::ArrayRef<uint8_t> In, size_t &At,
                                uint64_t Base) {
  if (At >= In.size())
    return failure("a DER element runs past its parent");
  Element E;
  const uint8_t Id = In[At++];
  E.Class = Id >> 6;
  E.Constructed = Id & 0x20;
  E.Tag = Id & 0x1F;
  if (E.Tag == 0x1F) {
    // A high tag number: base-128 digits, the last without its top bit.
    E.Tag = 0;
    for (unsigned Digits = 0;; ++Digits) {
      if (At >= In.size() || Digits == 5)
        return failure("a DER tag number runs past its parent");
      const uint8_t Digit = In[At++];
      E.Tag = (E.Tag << 7) | (Digit & 0x7F);
      if (!(Digit & 0x80))
        break;
    }
  }
  if (At >= In.size())
    return failure("a DER length runs past its parent");
  uint64_t Length = In[At++];
  if (Length == 0x80)
    return failure("a DER element of indefinite length");
  if (Length > 0x80) {
    const unsigned Bytes = Length & 0x7F;
    if (Bytes > 8 || In.size() - At < Bytes)
      return failure("a DER length runs past its parent");
    Length = 0;
    for (unsigned K = 0; K < Bytes; ++K)
      Length = (Length << 8) | In[At++];
  }
  if (In.size() - At < Length)
    return failure("a DER element of " + llvm::Twine(Length) +
                   " bytes runs past its parent");
  E.Contents = In.slice(At, size_t(Length));
  E.Offset = Base + At;
  At += size_t(Length);
  return E;
}

/// The elements \p Parent holds.
llvm::Expected<std::vector<Element>> children(const Element &Parent) {
  std::vector<Element> Out;
  for (size_t At = 0; At < Parent.Contents.size();) {
    if (Out.size() >= limits::loader::kMaxImg4Elements)
      return failure("a DER element holds more than " +
                     llvm::Twine(limits::loader::kMaxImg4Elements) +
                     " elements");
    llvm::Expected<Element> E = element(Parent.Contents, At, Parent.Offset);
    if (!E)
      return E.takeError();
    Out.push_back(*E);
  }
  return Out;
}

std::string text(const Element &E) {
  return std::string(E.Contents.begin(), E.Contents.end());
}

bool isText(const Element &E) {
  return E.universal(kIA5String) || E.universal(kUTF8String);
}

llvm::Expected<uint64_t> integer(const Element &E) {
  if (!E.universal(kInteger) || E.Contents.empty())
    return failure("a DER INTEGER is expected");
  llvm::ArrayRef<uint8_t> Digits = E.Contents;
  // A positive number may begin with a zero byte for its sign.
  if (Digits.size() > 1 && Digits[0] == 0)
    Digits = Digits.drop_front();
  if (Digits.size() > 8 || (E.Contents[0] & 0x80))
    return failure("a DER INTEGER outside 0 to 2^64");
  uint64_t V = 0;
  for (uint8_t D : Digits)
    V = (V << 8) | D;
  return V;
}

/// The four characters a private tag number spells.
std::string fourCC(uint64_t Tag) {
  std::string Name;
  for (int Shift = 24; Shift >= 0; Shift -= 8)
    Name.push_back(char((Tag >> Shift) & 0xFF));
  return Name;
}

/// The SEQUENCE of a name and a value a property's private tag holds.
llvm::Expected<std::pair<std::string, Element>> propertyBody(const Element &E) {
  if (E.Class != kPrivate || !E.Constructed)
    return failure("a property is expected");
  llvm::Expected<std::vector<Element>> Inner = children(E);
  if (!Inner)
    return Inner.takeError();
  if (Inner->size() != 1 || !(*Inner)[0].universal(kSequence))
    return failure("property " + fourCC(E.Tag) + " holds no SEQUENCE");
  llvm::Expected<std::vector<Element>> Pair = children((*Inner)[0]);
  if (!Pair)
    return Pair.takeError();
  if (Pair->size() != 2 || !isText((*Pair)[0]))
    return failure("property " + fourCC(E.Tag) + " is no name and value");
  const std::string Name = text((*Pair)[0]);
  if (Name != fourCC(E.Tag))
    return failure("property " + fourCC(E.Tag) + " is named " + Name);
  return std::pair<std::string, Element>{Name, (*Pair)[1]};
}

llvm::Expected<Property> property(const Element &E) {
  llvm::Expected<std::pair<std::string, Element>> Body = propertyBody(E);
  if (!Body)
    return Body.takeError();
  Property P;
  P.Name = Body->first;
  const Element &V = Body->second;
  if (V.universal(kInteger)) {
    llvm::Expected<uint64_t> N = integer(V);
    if (!N)
      return N.takeError();
    P.Type = Property::Integer;
    P.Number = *N;
  } else if (V.universal(kBoolean) && V.Contents.size() == 1) {
    P.Type = Property::Boolean;
    P.Number = V.Contents[0] != 0;
  } else if (isText(V)) {
    P.Type = Property::Text;
    P.Data.assign(V.Contents.begin(), V.Contents.end());
  } else {
    P.Type = V.universal(kOctetString) ? Property::Bytes : Property::Other;
    P.Data.assign(V.Contents.begin(), V.Contents.end());
  }
  return P;
}

/// The properties a SET holds.
llvm::Expected<std::vector<Property>> properties(const Element &Set) {
  if (!Set.universal(kSet))
    return failure("a SET of properties is expected");
  llvm::Expected<std::vector<Element>> Items = children(Set);
  if (!Items)
    return Items.takeError();
  std::vector<Property> Out;
  for (const Element &Item : *Items) {
    llvm::Expected<Property> P = property(Item);
    if (!P)
      return P.takeError();
    Out.push_back(std::move(*P));
  }
  return Out;
}

llvm::Expected<std::vector<Element>> namedSequence(const Element &E,
                                                   llvm::StringRef Name) {
  if (!E.universal(kSequence))
    return failure("an " + Name + " is no SEQUENCE");
  llvm::Expected<std::vector<Element>> Items = children(E);
  if (!Items)
    return Items.takeError();
  if (Items->empty() || !isText((*Items)[0]) || text((*Items)[0]) != Name)
    return failure("the SEQUENCE is no " + Name);
  return Items;
}

llvm::Expected<Payload> readPayload(const Element &E) {
  llvm::Expected<std::vector<Element>> Items = namedSequence(E, "IM4P");
  if (!Items)
    return Items.takeError();
  if (Items->size() < 4 || !isText((*Items)[1]) || !isText((*Items)[2]) ||
      !(*Items)[3].universal(kOctetString))
    return failure("an IM4P is no type, description and payload");
  Payload P;
  P.Type = text((*Items)[1]);
  P.Description = text((*Items)[2]);
  P.Data = (*Items)[3].Contents;
  P.DataOffset = (*Items)[3].Offset;
  for (size_t K = 4; K < Items->size(); ++K) {
    const Element &Extra = (*Items)[K];
    if (Extra.universal(kOctetString) && P.Keybags.empty()) {
      // The keybags: DER of their own, a SEQUENCE of SEQUENCEs.
      size_t At = 0;
      llvm::Expected<Element> Bags = element(Extra.Contents, At, Extra.Offset);
      if (!Bags)
        return Bags.takeError();
      if (!Bags->universal(kSequence) || At != Extra.Contents.size())
        return failure("an IM4P's keybags are no SEQUENCE");
      llvm::Expected<std::vector<Element>> List = children(*Bags);
      if (!List)
        return List.takeError();
      for (const Element &Bag : *List) {
        llvm::Expected<std::vector<Element>> Fields =
            Bag.universal(kSequence)
                ? children(Bag)
                : llvm::Expected<std::vector<Element>>(
                      failure("an IM4P keybag is no SEQUENCE"));
        if (!Fields)
          return Fields.takeError();
        if (Fields->size() != 3 || !(*Fields)[1].universal(kOctetString) ||
            !(*Fields)[2].universal(kOctetString))
          return failure("an IM4P keybag is no type, IV and key");
        llvm::Expected<uint64_t> Type = integer((*Fields)[0]);
        if (!Type)
          return Type.takeError();
        Keybag K;
        K.Type = *Type;
        K.IV.assign((*Fields)[1].Contents.begin(), (*Fields)[1].Contents.end());
        K.Key.assign((*Fields)[2].Contents.begin(),
                     (*Fields)[2].Contents.end());
        P.Keybags.push_back(std::move(K));
      }
      if (P.Keybags.empty())
        return failure("an IM4P's keybags hold none");
    } else if (Extra.universal(kSequence) && !P.DecodedSize) {
      llvm::Expected<std::vector<Element>> Fields = children(Extra);
      if (!Fields)
        return Fields.takeError();
      if (Fields->size() != 2)
        return failure("an IM4P's compression information is no kind and "
                       "size");
      llvm::Expected<uint64_t> Kind = integer((*Fields)[0]);
      if (!Kind)
        return Kind.takeError();
      llvm::Expected<uint64_t> Size = integer((*Fields)[1]);
      if (!Size)
        return Size.takeError();
      if (*Kind != 1)
        return failure("an IM4P's compression information is of kind " +
                       llvm::Twine(*Kind));
      P.DecodedSize = *Size;
    } else if (Extra.is(kContext, 0) && Extra.Constructed &&
               P.Properties.empty()) {
      llvm::Expected<std::vector<Element>> Inner = children(Extra);
      if (!Inner)
        return Inner.takeError();
      if (Inner->size() != 1)
        return failure("an IM4P's payload properties are no PAYP");
      llvm::Expected<std::vector<Element>> Payp =
          namedSequence((*Inner)[0], "PAYP");
      if (!Payp)
        return Payp.takeError();
      if (Payp->size() != 2)
        return failure("an IM4P's PAYP is no SET of properties");
      llvm::Expected<std::vector<Property>> Props = properties((*Payp)[1]);
      if (!Props)
        return Props.takeError();
      P.Properties = std::move(*Props);
    } else {
      return failure("an IM4P holds an element of unknown kind after its "
                     "payload");
    }
  }
  return P;
}

llvm::Expected<Manifest> readManifest(const Element &E) {
  llvm::Expected<std::vector<Element>> Items = namedSequence(E, "IM4M");
  if (!Items)
    return Items.takeError();
  if (Items->size() < 3 || !(*Items)[2].universal(kSet))
    return failure("an IM4M is no version and SET");
  Manifest M;
  llvm::Expected<uint64_t> Version = integer((*Items)[1]);
  if (!Version)
    return Version.takeError();
  M.Version = *Version;
  llvm::Expected<std::vector<Element>> Body = children((*Items)[2]);
  if (!Body)
    return Body.takeError();
  for (const Element &Manb : *Body) {
    llvm::Expected<std::pair<std::string, Element>> Board = propertyBody(Manb);
    if (!Board)
      return Board.takeError();
    if (Board->first != "MANB" || !Board->second.universal(kSet))
      return failure("an IM4M's SET holds " + Board->first + ", not MANB");
    llvm::Expected<std::vector<Element>> Groups = children(Board->second);
    if (!Groups)
      return Groups.takeError();
    for (const Element &Group : *Groups) {
      llvm::Expected<std::pair<std::string, Element>> Named =
          propertyBody(Group);
      if (!Named)
        return Named.takeError();
      llvm::Expected<std::vector<Property>> Props = properties(Named->second);
      if (!Props)
        return Props.takeError();
      if (Named->first == "MANP")
        M.ManifestProperties = std::move(*Props);
      else
        M.Images.push_back({Named->first, std::move(*Props)});
    }
  }
  M.Signed = Items->size() > 3 && (*Items)[3].universal(kOctetString);
  return M;
}

llvm::Expected<std::vector<Property>> readRestore(const Element &E) {
  llvm::Expected<std::vector<Element>> Items = namedSequence(E, "IM4R");
  if (!Items)
    return Items.takeError();
  if (Items->size() != 2)
    return failure("an IM4R is no SET of properties");
  return properties((*Items)[1]);
}

/// The SEQUENCE a context tag holds explicitly.
llvm::Expected<Element> explicitSequence(const Element &E) {
  llvm::Expected<std::vector<Element>> Inner = children(E);
  if (!Inner)
    return Inner.takeError();
  if (Inner->size() != 1)
    return failure("an IMG4's tagged element holds " +
                   llvm::Twine(Inner->size()) + " elements");
  return (*Inner)[0];
}

} // namespace

std::string Property::Value() const {
  switch (Type) {
  case Integer:
    return "0x" + llvm::utohexstr(Number, /*LowerCase=*/true);
  case Boolean:
    return Number ? "true" : "false";
  case Text:
    return std::string(Data.begin(), Data.end());
  default:
    return llvm::toHex(Data, /*LowerCase=*/true);
  }
}

Compression Payload::compression() const {
  if (Data.size() >= 8 && std::memcmp(Data.data(), "complzss", 8) == 0)
    return Compression::LZSS;
  if (compression::isLZFSE(Data))
    return Compression::LZFSE;
  return Compression::None;
}

bool isImg4(llvm::ArrayRef<uint8_t> Bytes) {
  size_t At = 0;
  llvm::Expected<Element> Top = element(Bytes, At, 0);
  if (!Top) {
    llvm::consumeError(Top.takeError());
    return false;
  }
  if (!Top->universal(kSequence) || !Top->Constructed)
    return false;
  size_t Inner = 0;
  llvm::Expected<Element> Name = element(Top->Contents, Inner, Top->Offset);
  if (!Name) {
    llvm::consumeError(Name.takeError());
    return false;
  }
  const std::string Tag = isText(*Name) ? text(*Name) : std::string();
  return Tag == "IMG4" || Tag == "IM4P" || Tag == "IM4M" || Tag == "IM4R";
}

llvm::Expected<Container> read(llvm::ArrayRef<uint8_t> Bytes) {
  size_t At = 0;
  llvm::Expected<Element> Top = element(Bytes, At, 0);
  if (!Top)
    return Top.takeError();
  if (At != Bytes.size())
    return failure("the file holds " + llvm::Twine(Bytes.size() - At) +
                   " bytes past its container");
  llvm::Expected<std::vector<Element>> Items = children(*Top);
  if (!Items)
    return Items.takeError();
  if (!Top->universal(kSequence) || Items->empty() || !isText((*Items)[0]))
    return failure("the file is no Image4 container");
  const std::string Name = text((*Items)[0]);
  Container C;
  if (Name == "IM4P") {
    C.Type = Container::IM4P;
    llvm::Expected<Payload> P = readPayload(*Top);
    if (!P)
      return P.takeError();
    C.Image = std::move(*P);
    return C;
  }
  if (Name == "IM4M") {
    C.Type = Container::IM4M;
    llvm::Expected<Manifest> M = readManifest(*Top);
    if (!M)
      return M.takeError();
    C.Signature = std::move(*M);
    return C;
  }
  if (Name == "IM4R") {
    C.Type = Container::IM4R;
    llvm::Expected<std::vector<Property>> R = readRestore(*Top);
    if (!R)
      return R.takeError();
    C.RestoreInfo = std::move(*R);
    return C;
  }
  if (Name != "IMG4")
    return failure("the file is no Image4 container");
  if (Items->size() < 2 || Items->size() > 4)
    return failure("an IMG4 holds " + llvm::Twine(Items->size()) + " elements");
  C.Type = Container::IMG4;
  llvm::Expected<Payload> P = readPayload((*Items)[1]);
  if (!P)
    return P.takeError();
  C.Image = std::move(*P);
  for (size_t K = 2; K < Items->size(); ++K) {
    const Element &Tagged = (*Items)[K];
    if (!Tagged.Constructed || Tagged.Class != kContext ||
        (Tagged.Tag != 0 && Tagged.Tag != 1))
      return failure("an IMG4 holds an element of unknown kind");
    llvm::Expected<Element> Inner = explicitSequence(Tagged);
    if (!Inner)
      return Inner.takeError();
    if (Tagged.Tag == 0) {
      llvm::Expected<Manifest> M = readManifest(*Inner);
      if (!M)
        return M.takeError();
      C.Signature = std::move(*M);
    } else {
      llvm::Expected<std::vector<Property>> R = readRestore(*Inner);
      if (!R)
        return R.takeError();
      C.RestoreInfo = std::move(*R);
    }
  }
  return C;
}

llvm::Expected<std::vector<uint8_t>> decode(const Payload &P,
                                            uint64_t MaxBytes) {
  if (P.encrypted())
    return failure("the " + P.Type +
                   " payload is encrypted under the keys "
                   "its " +
                   llvm::Twine(P.Keybags.size()) +
                   " keybags wrap, which this reader does not hold");
  switch (P.compression()) {
  case Compression::LZSS: {
    constexpr size_t kHeaderBytes = 0x180;
    if (P.Data.size() < kHeaderBytes)
      return failure("the payload's complzss header is cut short");
    using llvm::support::endian::read32be;
    const uint32_t Checksum = read32be(P.Data.data() + 8);
    const uint32_t Size = read32be(P.Data.data() + 12);
    const uint32_t Packed = read32be(P.Data.data() + 16);
    if (Packed > P.Data.size() - kHeaderBytes)
      return failure("the payload's " + llvm::Twine(Packed) +
                     " bytes of LZSS run past it");
    if (Size > MaxBytes)
      return failure("the payload decodes to " + llvm::Twine(Size) +
                     " bytes, more than " + llvm::Twine(MaxBytes));
    llvm::Expected<std::vector<uint8_t>> Out =
        compression::decodeLZSS(P.Data.slice(kHeaderBytes, Packed), Size);
    if (!Out)
      return Out.takeError();
    if (compression::adler32(*Out) != Checksum)
      return failure("the payload's LZSS decodes to bytes whose Adler-32 is "
                     "not its header's");
    return Out;
  }
  case Compression::LZFSE: {
    llvm::ArrayRef<uint8_t> Rest;
    llvm::Expected<std::vector<uint8_t>> Out =
        compression::decodeLZFSE(P.Data, MaxBytes, &Rest);
    if (!Out)
      return Out.takeError();
    if (P.DecodedSize && *P.DecodedSize != Out->size())
      return failure("the payload's LZFSE decodes to " +
                     llvm::Twine(Out->size()) + " bytes, not the " +
                     llvm::Twine(*P.DecodedSize) +
                     " its compression information gives");
    return Out;
  }
  case Compression::None:
    break;
  }
  if (P.Data.size() > MaxBytes)
    return failure("the payload is " + llvm::Twine(P.Data.size()) +
                   " bytes, more than " + llvm::Twine(MaxBytes));
  return std::vector<uint8_t>(P.Data.begin(), P.Data.end());
}

llvm::Expected<BinaryImage>
Img4Loader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
Img4Loader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  llvm::Expected<Container> C =
      read(llvm::arrayRefFromStringRef(Buffer.getBuffer()));
  if (!C)
    return C.takeError();
  if (!C->Image)
    return failure("the file holds no payload, only an IM4M or IM4R");
  llvm::Expected<std::vector<uint8_t>> Bytes =
      decode(*C->Image, limits::loader::kMaxImg4PayloadBytes);
  if (!Bytes)
    return Bytes.takeError();
  const llvm::StringRef Data = llvm::toStringRef(*Bytes);
  if (magicToFormat(llvm::identify_magic(Data)) != BinaryFormat::MachO)
    return failure("the " + C->Image->Type +
                   " payload is no Mach-O image; the object inspector "
                   "extracts it");
  // The payload's name, after the file's.
  const std::string Name =
      (Buffer.getBufferIdentifier() + ":" + C->Image->Type).str();
  MachOLoader Payload;
  Payload.setMember(Member);
  return Payload.loadBuffer(llvm::MemoryBufferRef(Data, Name));
}

} // namespace neverd::img4

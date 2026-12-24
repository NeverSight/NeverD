//===- Img4Fixture.h - Image4 containers the tests write --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// DER of Image4 containers for the tests: IM4P payloads plain, in a
/// complzss header over literal-only LZSS, or in an LZFSE stream of one raw
/// block; IMG4 files with a manifest and restore info.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_IMG4FIXTURE_H
#define NEVERD_UNITTESTS_LOADER_IMG4FIXTURE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace neverd::test::img4fx {

using Bytes = std::vector<uint8_t>;

/// An element of the identifier octets \p Id, its definite length and its
/// contents.
inline Bytes der(Bytes Id, llvm::ArrayRef<uint8_t> Contents) {
  Bytes Out = std::move(Id);
  const uint64_t N = Contents.size();
  if (N < 0x80) {
    Out.push_back(uint8_t(N));
  } else {
    Bytes Length;
    for (uint64_t V = N; V; V >>= 8)
      Length.insert(Length.begin(), uint8_t(V));
    Out.push_back(uint8_t(0x80 | Length.size()));
    Out.insert(Out.end(), Length.begin(), Length.end());
  }
  Out.insert(Out.end(), Contents.begin(), Contents.end());
  return Out;
}

inline Bytes join(std::initializer_list<Bytes> Parts) {
  Bytes Out;
  for (const Bytes &P : Parts)
    Out.insert(Out.end(), P.begin(), P.end());
  return Out;
}

inline Bytes ia5(llvm::StringRef Text) {
  return der({0x16}, llvm::arrayRefFromStringRef(Text));
}
inline Bytes octets(llvm::ArrayRef<uint8_t> Data) { return der({0x04}, Data); }
inline Bytes integer(uint64_t V) {
  Bytes Digits;
  do {
    Digits.insert(Digits.begin(), uint8_t(V));
    V >>= 8;
  } while (V);
  if (Digits.front() & 0x80)
    Digits.insert(Digits.begin(), 0);
  return der({0x02}, Digits);
}
inline Bytes sequence(std::initializer_list<Bytes> Parts) {
  return der({0x30}, join(Parts));
}
inline Bytes set(std::initializer_list<Bytes> Parts) {
  return der({0x31}, join(Parts));
}
inline Bytes context(uint8_t N, const Bytes &Inner) {
  return der({uint8_t(0xA0 | N)}, Inner);
}

/// A property: a constructed private tag whose number spells \p Name,
/// around a SEQUENCE of the name and \p Value.
inline Bytes property(llvm::StringRef Name, const Bytes &Value) {
  uint64_t Tag = 0;
  for (char C : Name)
    Tag = (Tag << 8) | uint8_t(C);
  Bytes Id{0xFF};
  Bytes Digits;
  for (uint64_t V = Tag; V; V >>= 7)
    Digits.insert(Digits.begin(), uint8_t(V & 0x7F));
  for (size_t K = 0; K + 1 < Digits.size(); ++K)
    Digits[K] |= 0x80;
  Id.insert(Id.end(), Digits.begin(), Digits.end());
  return der(Id, sequence({ia5(Name), Value}));
}

/// \p Payload in a complzss header over LZSS of literals alone.
inline Bytes complzss(llvm::ArrayRef<uint8_t> Payload) {
  Bytes Packed;
  for (size_t At = 0; At < Payload.size(); At += 8) {
    Packed.push_back(0xFF);
    for (size_t K = At; K < At + 8 && K < Payload.size(); ++K)
      Packed.push_back(Payload[K]);
  }
  uint32_t A = 1, B = 0;
  for (uint8_t Byte : Payload) {
    A = (A + Byte) % 65521;
    B = (B + A) % 65521;
  }
  Bytes Header(0x180, 0);
  const char Magic[] = "complzss";
  for (unsigned K = 0; K < 8; ++K)
    Header[K] = uint8_t(Magic[K]);
  const auto Put = [&](unsigned At, uint32_t V) {
    for (unsigned K = 0; K < 4; ++K)
      Header[At + K] = uint8_t(V >> (24 - 8 * K));
  };
  Put(8, B << 16 | A);
  Put(12, uint32_t(Payload.size()));
  Put(16, uint32_t(Packed.size()));
  Put(20, 1);
  Header.insert(Header.end(), Packed.begin(), Packed.end());
  return Header;
}

/// \p Payload as an LZFSE stream of one raw block.
inline Bytes lzfseRaw(llvm::ArrayRef<uint8_t> Payload) {
  Bytes Out{'b', 'v', 'x', '-'};
  for (unsigned K = 0; K < 4; ++K)
    Out.push_back(uint8_t(Payload.size() >> (8 * K)));
  Out.insert(Out.end(), Payload.begin(), Payload.end());
  Out.insert(Out.end(), {'b', 'v', 'x', '$'});
  return Out;
}

/// An IM4P of \p Type holding \p Data, with \p Extra elements after it.
inline Bytes im4p(llvm::StringRef Type, llvm::ArrayRef<uint8_t> Data,
                  std::initializer_list<Bytes> Extra = {}) {
  Bytes Items =
      join({ia5("IM4P"), ia5(Type), ia5("NeverD test payload"), octets(Data)});
  for (const Bytes &E : Extra)
    Items.insert(Items.end(), E.begin(), E.end());
  return der({0x30}, Items);
}

/// An IMG4 of \p Payload, with a manifest of MANP's CHIP and BNCH and
/// \p Image's digest, and restore info of its boot nonce.
inline Bytes img4File(const Bytes &Payload, llvm::StringRef Image) {
  const Bytes Manifest = sequence(
      {ia5("IM4M"), integer(0),
       set({property(
           "MANB",
           set({property("MANP", set({property("CHIP", integer(0x8103)),
                                      property("BNCH", octets({1, 2, 3, 4}))})),
                property(Image,
                         set({property("DGST", octets({9, 8, 7}))}))}))}),
       octets({0xAA, 0xBB}), sequence({})});
  const Bytes Restore = sequence(
      {ia5("IM4R"), set({property("BNCN", octets({1, 2, 3, 4, 5, 6, 7, 8}))})});
  return sequence(
      {ia5("IMG4"), Payload, context(0, Manifest), context(1, Restore)});
}

} // namespace neverd::test::img4fx

#endif // NEVERD_UNITTESTS_LOADER_IMG4FIXTURE_H

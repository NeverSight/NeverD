//===- SupportSHA512Tests.cpp - SHA-384/512 streaming and alignment ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/SHA512.h"

#include "gtest/gtest.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace {

struct Vector {
  std::size_t Size;
  std::string_view SHA384;
  std::string_view SHA512;
};

// Independent SHA-384 and SHA-512 values for byte i = (37*i+11) mod 256.
// Include both sides of the 112-byte padding and 128-byte block boundaries.
constexpr Vector Vectors[] = {
    {0,
     "38b060a751ac96384cd9327eb1b1e36a21fdb71114be0743"
     "4c0cc7bf63f6e1da274edebfe76f65fbd51ad2f14898b95b",
     "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
     "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"},
    {1,
     "2deb5d512a82fb61b846799f41367b0172a8a82a4b1539fa"
     "9f3fd148bdd1db7eb053b452eb916523186cbbe41e9f2fbb",
     "527cff2b6fdfbc0f54fe092b17d6d8c7e22500242635fa56981e85a64da6ce8a"
     "12a3a66cf69fd48f588bcba9bad141b8e351a0cdd4925ae57289933eec1fc153"},
    {111,
     "d6517d210fc664af0e137a4ca19d7a299465109f40cc0fa9"
     "ac7f9d4ac9c77e6687f3cb060890ef7e96f9f5252dc528ab",
     "4d1db900250c96436052fbca79c13acbf378aad9c35b87d94c3803264df61fd2"
     "2cbd327c8938d024db372abf4208934ee09367d571d6c670bf74ee07b83e7506"},
    {112,
     "76078618f7c580d9ca1f9990c2adb38a899f7feda86153dd"
     "a507b72f1bbafb046ab835aa8d325a89a67e3deb81ad1ad5",
     "dfb715ca3478a894302ace39c42d1d6646e1044f2247a6274d8b42d155d2fdbe"
     "7017195e85cfba96bedc51f84c44638978a540039ff09c64cef6c0c5ccc8f7b6"},
    {127,
     "17ed2932ea5246073ae8240a06ec458b15bfd72d792520d0"
     "c319b84f97532d408fb7d2c39cd3710165914994f44a70f8",
     "f93a0e7465b294188e8aa2b1cc2e98bc8d5115d46f51c7a9ec599b9d9f96a80f"
     "ef6a4f226b648c89bd9eac23b3d64264898b568d915c66666c44cd0319e2ef56"},
    {128,
     "13274b7eaabb6a3203608240e792e825ddb816853a66fde0"
     "47b368cc7638d61b9f215323c4160677301ae4d178cd8579",
     "0b4815d35f9d07b1a30de2790e1be2a720234295cd7b4d9e9af51719ff90019f"
     "1fe6d4e402a7dcc4177085023dc460ab743dad9b2c1dda42662bda5d3b2e155b"},
    {129,
     "f07f92376b47fb9d34ff613a44f18b04b55fb1c480b07de4"
     "e08a0e9bd484ffa765c21671c341c70b4024e6bdcda709e4",
     "1809db04d02717483e04bc4333a14308bd2d0213ba7bf2c63f11eb1b8a0af825"
     "2e67fd104fd466fb95f945539824d8e4183155fa5ced0bee3dad46d9384a0bd5"},
    {255,
     "be0d71c9736c330b0c2041bb4692a6b5c0a5f85ee7c31467"
     "35f1a0c1e2101102c931442f33f50b5274be129d8f8bb0e4",
     "e5ce8d678c35050eb39bff5152607d2efac48ce297cf6fcafc70512af8089c1c"
     "c2f5a660d86d43f7474b7bb77a4145c60ff29dc5ee48287b34c481ff955c2acc"},
    {256,
     "a6ddab74745c724b373a19d6f4d1e1d1cbac23f59da57a01"
     "9fb77408dfd2ab4103d9dd675b909137d7817321ed7a1bd9",
     "00086aa6fcb4bb59f284fe8079038293aa2c430c4c635663cc04239e5c13d38d"
     "97eaf425edf0aab91cfaec9915a6e297efe64dbda38d3886862ab5232b1e7160"},
    {257,
     "7d47c9ed792c9cd08f654011357932403aa854e47fcb66a6"
     "dbd7f3eeee2bfc609d5567c57e862d09b6352b47aa1109f9",
     "88a300914309bac9cbf236aa1109ae61b22620c6606db4a231979546e2e867a8"
     "e9d317d440a3a782dd6c8e47046d8579a92e62681854d3939773ab3255ab8e5d"},
    {1024,
     "23d645e5e413ef6469e26cc2805d39aa00122df7555f42f9"
     "4c3309da18a1cc17a02d4d0a452c0a94ef9b8ad19553476b",
     "d4536c1a6603ee586bbccbd86ccb4b47d7e91e5187c24fc7472e3d7d799a9682"
     "8ccee1df3d7f033bc220afc382d64ad6174e01c6749bec025ef9d9a963f7b2b7"},
};

std::string toHex(std::string_view Bytes) {
  constexpr char Hex[] = "0123456789abcdef";
  std::string Out;
  Out.reserve(Bytes.size() * 2);
  for (unsigned char Byte : Bytes) {
    Out += Hex[Byte >> 4];
    Out += Hex[Byte & 15];
  }
  return Out;
}

TEST(SHA512, UnalignedAndSplitKnownVectors) {
  constexpr std::size_t Offsets[] = {0, 1, 3, 7};
  constexpr std::size_t Chunks[] = {1, 17, 128, 1024};
  for (const auto &V : Vectors)
    for (bool Use384 : {false, true})
      for (std::size_t Offset : Offsets) {
        std::string Storage(V.Size + Offset, '\0');
        for (std::size_t I = 0; I < V.Size; ++I)
          Storage[Offset + I] = static_cast<char>((I * 37 + 11) & 255);
        const auto Input = std::string_view(Storage).substr(Offset);
        const auto Expected = Use384 ? V.SHA384 : V.SHA512;
        for (std::size_t Chunk : Chunks) {
          SCOPED_TRACE(V.Size);
          SCOPED_TRACE(Use384);
          SCOPED_TRACE(Offset);
          SCOPED_TRACE(Chunk);
          neverd::SHA512 Digest(Use384);
          for (std::size_t I = 0; I < Input.size(); I += Chunk)
            Digest.update(Input.substr(I, std::min(Chunk, Input.size() - I)));
          EXPECT_EQ(toHex(Digest.result()), Expected);
          EXPECT_EQ(toHex(Digest.result()), Expected);
        }
      }
}

TEST(SHA512, ReadingDigestDoesNotConsumeStream) {
  for (bool Use384 : {false, true}) {
    neverd::SHA512 Prefix(Use384), Full(Use384);
    std::string Data(257, '\0');
    for (std::size_t I = 0; I < Data.size(); ++I)
      Data[I] = static_cast<char>((I * 37 + 11) & 255);
    Prefix.update(std::string_view(Data).substr(0, 112));
    EXPECT_EQ(toHex(Prefix.result()), Use384 ? Vectors[3].SHA384
                                            : Vectors[3].SHA512);
    Prefix.update(std::string_view(Data).substr(112));
    Full.update(Data);
    EXPECT_EQ(Prefix.result(), Full.result());
    EXPECT_EQ(toHex(Prefix.result()), Use384 ? Vectors[9].SHA384
                                            : Vectors[9].SHA512);
  }
}

} // namespace

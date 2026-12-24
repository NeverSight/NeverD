//===- AppleCompressionTests.cpp - Apple's compression formats ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The LZFSE, LZVN and LZSS decoders on streams Apple's reference encoder
/// wrote (an LZFSE block of compressed tables over text and over zeros, an
/// LZVN block), on the same block with its tables written out (v1), on a
/// raw block that an LZVN block's match reaches back into, on an LZSS stream
/// laid out by hand, and on streams cut short, corrupted or decoding to more
/// than their caller allows.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/support/AppleCompression.h"

#include "llvm/ADT/StringExtras.h"

#include <cstdint>
#include <string>
#include <vector>

using namespace neverd::compression;

namespace {

// 1196 bytes.
constexpr const char kWords[] =
    "6276783288130000b400c0050004024007cdbf8b37a00330ac0000003e20b000bf411351"
    "044004017b74d375928eb804042f5c6b661e1d1c9c7c003747ebeceee2e060cd75717130"
    "2ef672a8000000000000370000bc1e0000000000fc06000000c0b30000000000003099c0"
    "04000000e0439837f343781c78082e99f337b8fc213e04eee77fc1e46500000000000000"
    "0000000000000000000000000000000000000000000000000000000000005025357c4759"
    "9430172b5415b367b280c604965536a0ff62a5de6d8b5f0e103dfb15bea8ebb725d2f4b3"
    "8355713012fb38dbe04a7a14ab92f7a2aab92e5f23e89e3fee275ada4bdf11c2067b7e89"
    "f2aafc1d782ed825acf6d41b000000000000000000000000303c292e4c114efc22c4b60a"
    "9598b110aecb8d5019e91fe4e1968d7d421276e7e250d63ced1526589f27f33caa9b65c2"
    "0c01613c0c19fb7cf74fe464c1725100be314204aa46635065566a26aa07bda05b3e8113"
    "1a2c79a1f0cff739815d955bedbfb6fc64874c9b15995223773e56a8776b9ffa8890769d"
    "b49b7ba43a32cd5bc2760d22162c1648c6caf62b543aa7f3f622016f63697e19a7355031"
    "548368653c75eeb2120676adefc16e3767fc06c6f24fe60f7f8e44069cbd44c652ec29a7"
    "707742a2f8b28c676a51f452d67efdbc4f16eb3f21caff6ebfb5282c408af002a9bc9e1c"
    "f11605f0bb2c849696d7ce5468ce2058b6dec0c19a67861ba1d0d2cb99f8e3446c3c5d76"
    "a40985c193c8157774f146717e8c93c0335c98add0d88704c1495ab7c68155e2aa190bb5"
    "487b73c06a83ed813911455822cbed83ceefe1d83c027730ecabbc033d59bdced84405c5"
    "2ae09b6ff994c25047644d88937319758ab33c2b2a5ba762208d9c17b51d68a3a6bb3d61"
    "a9073f4c15903e5d80e49cdedc00081f00e2d7ede19c70e96fae41df412e3b0bbe6d1a1f"
    "f613acf318479165137af200afb3023d342ebfc322bbba020a02ab211d1c5e6206161ebc"
    "50a3890e1b3da2b5f5e70b9024063f49cdd8e92661b35e982c5421f7f1c4d127dba5bc38"
    "a57008f5ec950ace947a90e13eec89bf3080e5c3bb5ae143a94bc25a6ad84920b638a5d5"
    "415435cd7d03ebaf393eadf83b36a50ec08cc64e7e02b2f423167c66fcc65afc3d040548"
    "011bde278a62c8c5fe9dfa5e659e7ca943137d0e82656fadc25f55e1e81e1ff94892d579"
    "3b4c37ffaa8d1ff7fc1f137c02bbc15b8f19ee122d6dc3f6b046ccccf791287a513f42e4"
    "40df2a74b0937f43e2a8981582cd0bfccde243e309ab763e902117ace83ce5bb45743a44"
    "886688440e801c083feed78bea708e089310ee862b2e6acfb0de085b43aaee283f1b227f"
    "4b2dad01d071c7f7f3d40d9d8aea85232b8017dfb95620d03f21e8f3456fcd9dd4fca2f5"
    "e8072698b0bd240c6ddf4542c7f31c906487897792db56a51a6849982019c28660237db0"
    "aecd336f52467a5058c0042451382f786aa06f83ede54c1da2f2aa2a408c09833f47978a"
    "8bbd6a76a278a3119a5ab0c00d38091b5c31b311891893d524acf35e4606fb103114b247"
    "13808657a96b01120fd0133dc58304258e9177a71b91039f74d3bf529ae80a7163689d20"
    "e437e559ed670ae227d48a859d746245282b425ae2d789ea7999cf88ce36c62114d74f06"
    "9de7e00f62767824";

// 187 bytes.
constexpr const char kZeros[] =
    "627678327011010004000000001f00700000000000350000820000003de8f00f4f420800"
    "00004000000000e04d78700e000000000000000000000000000000e0d107000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000e4d3ffffff"
    "fffffffffffffffffffffffffffffffffff7ffffffffffffffffffffffffffffffffff0f"
    "ff5f0162767824";

// 36 bytes.
constexpr const char kSmall[] =
    "6276786e1700000014000000e668656c6c6f203806f6e16f060000000000000062767824";

// The 772-byte v1 header of kWords's block: its tables written out.
constexpr const char kWordsV1Header[] =
    "6276783188130000fc030000b4000000040200005c000000a0030000fdffffff0701f303"
    "bb00de00fcffffff3e0008000b0033000300020002000100000001000100000001000000"
    "0000000000000000010000000100000000000100000000000000010003000c000b000300"
    "05000a000200030004000200010005000100000000000000010000000000010009000100"
    "050005000600020006000c00080008000a0019000b000c0005000e000f00090008000800"
    "050006000500090009000800040009000700050001000400010001000100000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000b0000000000000000000000000000000000000092000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000003300"
    "000000000000000000000000000000000000000000000000000000000000440000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000006000000060000000000000006000000000000000000000000000000"
    "0000000000000000000000000000000000000000390006000b0006003900500000002800"
    "1100000006000600330011005b00390000001700060077000000060000004a0000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000";

constexpr size_t kWordsHeaderBytes = 172;

std::vector<uint8_t> bytesOf(const char *Hex) {
  const std::string Bytes = llvm::fromHex(Hex);
  return std::vector<uint8_t>(Bytes.begin(), Bytes.end());
}

// The text kWords holds: words picked by a linear congruential generator.
std::vector<uint8_t> words(size_t N) {
  static const char *const Words[] = {"kernel", "cache", "extension", "driver",
                                      "probe",  "the",   "of",        "IOKit",
                                      "0x",     "map"};
  uint32_t X = 12345;
  std::vector<uint8_t> Out;
  while (Out.size() < N) {
    X = (X * 1103515245u + 12345u) & 0x7fffffffu;
    for (const char *C = Words[(X >> 16) % 10]; *C; ++C)
      Out.push_back(uint8_t(*C));
    Out.push_back((X >> 8) % 7 == 0 ? '\n' : ' ');
  }
  Out.resize(N);
  return Out;
}

std::string failureOf(llvm::Expected<std::vector<uint8_t>> Result) {
  if (Result)
    return "";
  return llvm::toString(Result.takeError());
}

TEST(AppleCompression, LZFSEBlocksTheReferenceEncoderWrote) {
  const auto Words = bytesOf(kWords);
  ASSERT_TRUE(isLZFSE(Words));
  auto Text = decodeLZFSE(Words, 1 << 20);
  ASSERT_TRUE(bool(Text)) << llvm::toString(Text.takeError());
  EXPECT_EQ(*Text, words(5000));
  auto Zeros = decodeLZFSE(bytesOf(kZeros), 1 << 20);
  ASSERT_TRUE(bool(Zeros)) << llvm::toString(Zeros.takeError());
  EXPECT_EQ(*Zeros, std::vector<uint8_t>(70000, 0));
  auto Small = decodeLZFSE(bytesOf(kSmall), 1 << 20);
  ASSERT_TRUE(bool(Small)) << llvm::toString(Small.takeError());
  EXPECT_EQ(std::string(Small->begin(), Small->end()),
            "hello hello hello hello");
  // The LZVN block's payload is an LZVN stream of its own.
  const auto LZVN = bytesOf(kSmall);
  const uint32_t Payload = LZVN[8] | LZVN[9] << 8;
  auto Alone = decodeLZVN(llvm::ArrayRef(LZVN).slice(12, Payload), 23);
  ASSERT_TRUE(bool(Alone)) << llvm::toString(Alone.takeError());
  EXPECT_EQ(*Alone, *Small);
}

TEST(AppleCompression, AV1BlockReadsAsItsV2Block) {
  const auto Words = bytesOf(kWords);
  std::vector<uint8_t> V1 = bytesOf(kWordsV1Header);
  ASSERT_EQ(V1.size(), 772u);
  V1.insert(V1.end(), Words.begin() + kWordsHeaderBytes, Words.end());
  auto Text = decodeLZFSE(V1, 1 << 20);
  ASSERT_TRUE(bool(Text)) << llvm::toString(Text.takeError());
  EXPECT_EQ(*Text, words(5000));
}

TEST(AppleCompression, AMatchReachesBackIntoTheBlockBefore) {
  // A raw block of eight bytes, then an LZVN block whose one match copies
  // six of them from eight back, then the end.
  std::vector<uint8_t> S;
  const auto Put32 = [&](uint32_t V) {
    for (int K = 0; K < 4; ++K)
      S.push_back(uint8_t(V >> (8 * K)));
  };
  Put32(0x2d787662);
  Put32(8);
  for (char C : std::string("ABCDEFGH"))
    S.push_back(uint8_t(C));
  Put32(0x6e787662);
  Put32(6);
  Put32(10);
  S.insert(S.end(), {0x18, 0x08, 0x06, 0, 0, 0, 0, 0, 0, 0});
  Put32(0x24787662);
  auto Out = decodeLZFSE(S, 64);
  ASSERT_TRUE(bool(Out)) << llvm::toString(Out.takeError());
  EXPECT_EQ(std::string(Out->begin(), Out->end()), "ABCDEFGHABCDEF");
  // Alone, the LZVN stream has no output to reach back into.
  EXPECT_NE(failureOf(decodeLZVN(llvm::ArrayRef(S).slice(28, 10), 6))
                .find("before the output's start"),
            std::string::npos);
}

TEST(AppleCompression, MalformedStreamsFailWithTheirReason) {
  const auto Words = bytesOf(kWords);
  // Cut short anywhere: an error, never a crash.
  for (size_t N = 0; N < Words.size(); N += 37)
    EXPECT_NE(
        failureOf(decodeLZFSE(llvm::ArrayRef(Words).take_front(N), 1 << 20)),
        "")
        << N;
  // Corrupted anywhere in the payload: an error or other bytes, bounded.
  for (size_t At = 40; At < Words.size(); At += 53) {
    auto Bad = Words;
    Bad[At] ^= 0x5A;
    if (auto Out = decodeLZFSE(Bad, 1 << 20))
      EXPECT_LE(Out->size(), 5000u);
    else
      llvm::consumeError(Out.takeError());
  }
  EXPECT_NE(failureOf(decodeLZFSE(Words, 4999)).find("more than 4999"),
            std::string::npos);
  auto Trailing = bytesOf(kSmall);
  Trailing.push_back(0);
  EXPECT_NE(failureOf(decodeLZFSE(Trailing, 64)).find("past its end"),
            std::string::npos);
  llvm::ArrayRef<uint8_t> Rest;
  ASSERT_TRUE(bool(decodeLZFSE(Trailing, 64, &Rest)));
  EXPECT_EQ(Rest.size(), 1u);
  EXPECT_NE(
      failureOf(decodeLZFSE(llvm::ArrayRef<uint8_t>({'b', 'v', 'x', '9'}), 64))
          .find("no block magic"),
      std::string::npos);
  // An LZVN stream of an undefined opcode, and one that ends too early.
  EXPECT_NE(failureOf(decodeLZVN({0x70, 0x06, 0, 0, 0, 0, 0, 0, 0}, 0))
                .find("undefined opcode 0x70"),
            std::string::npos);
  EXPECT_NE(
      failureOf(decodeLZVN({0xE3, 'a', 'b', 'c', 0x06, 0, 0, 0, 0, 0, 0, 0}, 4))
          .find("decodes to 3 bytes, not its 4"),
      std::string::npos);
}

TEST(AppleCompression, LZSSReadsItsRingOfSpaces) {
  // Flags 0b11110110: a match of three bytes at ring position 0 (spaces),
  // then the literals 'a' 'b'; then a match of four bytes reaching the
  // literals just written (ring 4078 + 3), then literals 'c' 'd' 'e' 'f'.
  const std::vector<uint8_t> S = {0xF6, 0x00, 0x00, 'a', 'b', 0xF1,
                                  0xF1, 'c',  'd',  'e', 'f'};
  auto Out = decodeLZSS(S, 3 + 2 + 4 + 4);
  ASSERT_TRUE(bool(Out)) << llvm::toString(Out.takeError());
  EXPECT_EQ(std::string(Out->begin(), Out->end()), "   abababcdef");
  EXPECT_NE(failureOf(decodeLZSS(S, 20)).find("decodes to 13 bytes"),
            std::string::npos);
  // The ring past its spaces holds nothing before it is written.
  EXPECT_NE(failureOf(decodeLZSS({0x00, 0xFF, 0xF0}, 3))
                .find("where nothing was written"),
            std::string::npos);
  EXPECT_EQ(adler32({'W', 'i', 'k', 'i', 'p', 'e', 'd', 'i', 'a'}),
            0x11E60398u);
}

} // namespace

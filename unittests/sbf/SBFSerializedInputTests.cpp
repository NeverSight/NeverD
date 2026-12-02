//===- SBFSerializedInputTests.cpp - Entrypoint contract checks ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Exercise complete serialized inputs and hostile lengths at the validation
/// boundary. Fixtures spell the two wire formats independently of the layout
/// table used by the reader.
///
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/solana/SBFSerializedInput.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace neverd::sbf {
namespace {

void appendWord(std::vector<uint8_t> &Bytes, uint64_t Value) {
  const size_t Offset = Bytes.size();
  Bytes.resize(Offset + 8);
  llvm::support::endian::write64le(Bytes.data() + Offset, Value);
}

void appendAccount(std::vector<uint8_t> &Bytes, AccountABI ABI,
                   uint64_t DataSize) {
  Bytes.insert(Bytes.end(), {255, 1, 0});
  if (ABI == AccountABI::V1) {
    Bytes.insert(Bytes.end(), {1, 0, 0, 0, 0});
    Bytes.insert(Bytes.end(), 64, 0xab); // key and owner
  } else {
    Bytes.insert(Bytes.end(), 32, 0xab); // key
  }
  appendWord(Bytes, 123); // lamports
  appendWord(Bytes, DataSize);
  Bytes.insert(Bytes.end(), DataSize, 0xcd);
  if (ABI == AccountABI::V1) {
    Bytes.insert(Bytes.end(), 10'240, 0);
    while (Bytes.size() % 8)
      Bytes.push_back(0);
  } else {
    Bytes.insert(Bytes.end(), 32, 0xef); // owner
    Bytes.push_back(1);                  // executable
  }
  appendWord(Bytes, UINT64_MAX); // rent epoch
}

void appendDuplicate(std::vector<uint8_t> &Bytes, AccountABI ABI,
                     uint8_t Index) {
  Bytes.push_back(Index);
  if (ABI == AccountABI::V1)
    Bytes.insert(Bytes.end(), 7, 0);
}

void appendTail(std::vector<uint8_t> &Bytes, uint64_t DataSize = 3) {
  appendWord(Bytes, DataSize);
  Bytes.insert(Bytes.end(), DataSize, 0x12);
  Bytes.insert(Bytes.end(), 32, 0x34);
}

std::vector<uint8_t> oneAccount(AccountABI ABI, uint64_t DataSize) {
  std::vector<uint8_t> Bytes;
  appendWord(Bytes, 1);
  appendAccount(Bytes, ABI, DataSize);
  appendTail(Bytes);
  return Bytes;
}

void expectInvalid(llvm::ArrayRef<uint8_t> Bytes, AccountABI ABI,
                   llvm::StringRef Diagnostic) {
  auto Result = validateSerializedInput(Bytes, ABI);
  ASSERT_FALSE(static_cast<bool>(Result));
  EXPECT_NE(llvm::toString(Result.takeError()).find(Diagnostic.str()),
            std::string::npos);
}

TEST(SBFSerializedInput, ChecksOnlyTheMappedHeapWord) {
  std::array<uint8_t, 9> Bytes{};
  Bytes.back() = 0xff;
  EXPECT_FALSE(static_cast<bool>(validateZeroHeapWord(kHeapStart, Bytes)));
  for (const auto Address : {kHeapStart + 1, kInputStart}) {
    auto Error = validateZeroHeapWord(Address, Bytes);
    ASSERT_TRUE(static_cast<bool>(Error));
    llvm::consumeError(std::move(Error));
  }
  auto Short =
      validateZeroHeapWord(kHeapStart, llvm::ArrayRef(Bytes).take_front(7));
  ASSERT_TRUE(static_cast<bool>(Short));
  llvm::consumeError(std::move(Short));
  for (size_t I = 0; I < sizeof(uint64_t); ++I) {
    Bytes[I] = 1;
    auto Nonzero = validateZeroHeapWord(kHeapStart, Bytes);
    ASSERT_TRUE(static_cast<bool>(Nonzero));
    llvm::consumeError(std::move(Nonzero));
    Bytes[I] = 0;
  }
}

TEST(SBFSerializedInput, ReadsBothLayoutsAcrossAlignmentAndDuplicateEntries) {
  for (auto ABI : {AccountABI::V0, AccountABI::V1}) {
    for (uint64_t DataSize = 0; DataSize <= 16; ++DataSize) {
      SCOPED_TRACE(static_cast<unsigned>(ABI));
      SCOPED_TRACE(DataSize);
      std::vector<uint8_t> Bytes;
      appendWord(Bytes, 4);
      appendAccount(Bytes, ABI, DataSize);
      const uint64_t Second = Bytes.size();
      appendAccount(Bytes, ABI, 3);
      const uint64_t Third = Bytes.size();
      appendDuplicate(Bytes, ABI, 0);
      const uint64_t Fourth = Bytes.size();
      appendDuplicate(Bytes, ABI, 2);
      const uint64_t Tail = Bytes.size();
      appendTail(Bytes);
      auto Layout = validateSerializedInput(Bytes, ABI);
      ASSERT_TRUE(static_cast<bool>(Layout))
          << llvm::toString(Layout.takeError());
      EXPECT_EQ(Layout->abi(), ABI);
      EXPECT_EQ(Layout->size(), Bytes.size());
      ASSERT_EQ(Layout->accounts().size(), 4u);
      const auto Accounts = Layout->accounts();
      EXPECT_EQ(Accounts[0].EntryOffset, 8u);
      EXPECT_EQ(Accounts[0].EndOffset, Second);
      EXPECT_EQ(Accounts[0].DataOffset, ABI == AccountABI::V0 ? 59u : 96u);
      EXPECT_EQ(Accounts[0].DataSize, DataSize);
      EXPECT_FALSE(Accounts[0].DuplicateIndex);
      EXPECT_EQ(Accounts[1].EntryOffset, Second);
      EXPECT_EQ(Accounts[1].EndOffset, Third);
      EXPECT_EQ(Accounts[2].EntryOffset, Third);
      EXPECT_EQ(Accounts[2].EndOffset, Fourth);
      EXPECT_EQ(Accounts[2].DuplicateIndex, 0);
      EXPECT_EQ(Accounts[3].EntryOffset, Fourth);
      EXPECT_EQ(Accounts[3].EndOffset, Tail);
      EXPECT_EQ(Accounts[3].DuplicateIndex, 2);
      for (size_t Index : {2u, 3u}) {
        EXPECT_EQ(Accounts[Index].DataOffset, Accounts[0].DataOffset);
        EXPECT_EQ(Accounts[Index].DataSize, DataSize);
      }
      EXPECT_EQ(Layout->instructionDataOffset(), Tail + 8);
      EXPECT_EQ(Layout->instructionDataSize(), 3u);
      EXPECT_EQ(Layout->programIDOffset(), Tail + 11);
    }
  }
}

TEST(SBFSerializedInput, RejectsEveryTruncatedPrefixAndTrailingByte) {
  for (auto ABI : {AccountABI::V0, AccountABI::V1}) {
    auto Bytes = oneAccount(ABI, 5);
    for (size_t Size = 0; Size < Bytes.size(); ++Size) {
      SCOPED_TRACE(Size);
      expectInvalid(llvm::ArrayRef(Bytes).take_front(Size), ABI, "truncated");
    }
    Bytes.push_back(0);
    expectInvalid(Bytes, ABI, "trailing bytes");
  }
}

TEST(SBFSerializedInput, RejectsOverflowAndTheLifinityCursorWrapWitness) {
  for (auto ABI : {AccountABI::V0, AccountABI::V1}) {
    auto Bytes = oneAccount(ABI, 0);
    for (uint64_t Length :
         {uint64_t(10'485'761), UINT64_MAX, uint64_t(0xfffffffe00000731)}) {
      // The last value made lifinity's next cursor land at 0x200002fa0,
      // and its slot 49776 store overwrite the account count in a call frame.
      llvm::support::endian::write64le(
          Bytes.data() + 8 + (ABI == AccountABI::V0 ? 43 : 80), Length);
      expectInvalid(Bytes, ABI, "account data length");
    }
    auto Empty = std::vector<uint8_t>(8, 0);
    appendWord(Empty, UINT64_MAX);
    expectInvalid(Empty, ABI, "instruction data length");
    llvm::support::endian::write64le(Bytes.data(), UINT64_MAX);
    expectInvalid(Bytes, ABI, "account count");
  }
}

TEST(SBFSerializedInput, RejectsForwardDuplicateIndicesAndInvalidFlags) {
  for (auto ABI : {AccountABI::V0, AccountABI::V1}) {
    for (uint8_t Marker : {0, 1, 254}) {
      auto Bytes = oneAccount(ABI, 0);
      Bytes[8] = Marker;
      expectInvalid(Bytes, ABI, "earlier account");
    }
    for (size_t Offset : {size_t(9), size_t(10),
                          ABI == AccountABI::V0 ? size_t(91) : size_t(11)}) {
      auto Bytes = oneAccount(ABI, 0);
      Bytes[Offset] = 2;
      expectInvalid(Bytes, ABI, "non-boolean");
    }
  }
  auto Bytes = oneAccount(AccountABI::V1, 0);
  Bytes[12] = 1;
  expectInvalid(Bytes, AccountABI::V1, "nonzero entry padding");
  Bytes.clear();
  appendWord(Bytes, 2);
  appendAccount(Bytes, AccountABI::V1, 0);
  appendDuplicate(Bytes, AccountABI::V1, 0);
  Bytes.back() = 1;
  appendTail(Bytes);
  expectInvalid(Bytes, AccountABI::V1, "nonzero entry padding");
}

TEST(SBFSerializedInput, AcceptsEmptyAndProtocolBoundaryInputs) {
  for (auto ABI : {AccountABI::V0, AccountABI::V1}) {
    for (uint64_t Count : {uint64_t(0), uint64_t(255)}) {
      std::vector<uint8_t> Bytes;
      appendWord(Bytes, Count);
      if (Count) {
        appendAccount(Bytes, ABI, 10'485'760);
        for (size_t Index = 1; Index < Count; ++Index)
          appendDuplicate(Bytes, ABI, 0);
      }
      appendTail(Bytes, 10'240);
      auto Layout = validateSerializedInput(Bytes, ABI);
      ASSERT_TRUE(static_cast<bool>(Layout))
          << llvm::toString(Layout.takeError());
      EXPECT_EQ(Layout->accounts().size(), Count);
      EXPECT_LE(Layout->size(), kMemoryRegionSize);
      if (Count) {
        llvm::support::endian::write64le(Bytes.data(), Count + 1);
        expectInvalid(Bytes, ABI, "account count");
      }
    }
  }
}

} // namespace
} // namespace neverd::sbf

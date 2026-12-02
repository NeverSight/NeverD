//===- SBFSerializedInput.cpp - Checked serialized input ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The contiguous serialization in Agave's pinned program-runtime serializer.
/// All cursor advancement is checked against the remaining bytes before any
/// addition. In particular, a guest-sized data_len cannot wrap into a frame.
///
//===----------------------------------------------------------------------===//

#include "neverd/sbf/solana/SBFSerializedInput.h"

#include "neverd/sbf/SBFConstants.h"
#include "neverd/sbf/solana/SBFPubkey.h"

#include "llvm/ADT/Twine.h"
#include "llvm/Support/Endian.h"

using namespace neverd::sbf;

namespace {
llvm::Error invalidInput(uint64_t Offset, const llvm::Twine &Reason) {
  return llvm::make_error<llvm::StringError>(
      "serialized input at byte " + llvm::Twine(Offset) + ": " + Reason,
      llvm::inconvertibleErrorCode());
}
} // namespace

llvm::Expected<SerializedInputLayout>
neverd::sbf::validateSerializedInput(llvm::ArrayRef<uint8_t> Bytes,
                                     AccountABI ABI) {
  SerializedInputLayout Result;
  Result.ABI = ABI;
  Result.Size = Bytes.size();
  if (Bytes.size() > kMemoryRegionSize)
    return invalidInput(0, "buffer crosses the input VM region");

  uint64_t Cursor = 0;
  const auto Take = [&](uint64_t Size) -> llvm::Error {
    if (Size > Bytes.size() - Cursor)
      return invalidInput(Cursor, "truncated buffer");
    Cursor += Size;
    return llvm::Error::success();
  };
  if (auto Error = Take(firstAccountOffset()))
    return std::move(Error);
  const uint64_t Count = llvm::support::endian::read64le(Bytes.data());
  if (Count > kMaxInstructionAccountCount)
    return invalidInput(0, "account count exceeds the protocol limit");
  Result.Accounts.reserve(Count);
  const auto &Info = getAccountABIInfo(ABI);
  const auto FieldOffset = [ABI](AccountField Field) {
    return getAccountFieldInfo(ABI, Field)->Offset;
  };
  const auto Boolean = [&](uint64_t Offset) -> llvm::Error {
    if (Bytes[Offset] > 1)
      return invalidInput(Offset, "non-boolean account flag");
    return llvm::Error::success();
  };
  const auto Zero = [&](uint64_t Begin, uint64_t End) -> llvm::Error {
    for (uint64_t Offset = Begin; Offset < End; ++Offset)
      if (Bytes[Offset])
        return invalidInput(Offset, "nonzero entry padding");
    return llvm::Error::success();
  };
  for (uint64_t Index = 0; Index < Count; ++Index) {
    SerializedAccountLayout Account;
    Account.EntryOffset = Cursor;
    if (auto Error = Take(1))
      return std::move(Error);
    const uint8_t Marker = Bytes[Account.EntryOffset];
    // The one-byte marker reserves 255 for an original account.
    if (Marker != kMaxInstructionAccountCount) {
      if (Marker >= Index)
        return invalidInput(Account.EntryOffset,
                            "duplicate index must name an earlier account");
      if (auto Error = Take(Info.DuplicateEntrySize - 1))
        return std::move(Error);
      if (auto Error = Zero(Account.EntryOffset + 1, Cursor))
        return std::move(Error);
      Account.DuplicateIndex = Marker;
      Account.DataOffset = Result.Accounts[Marker].DataOffset;
      Account.DataSize = Result.Accounts[Marker].DataSize;
    } else {
      if (auto Error = Take(accountFixedSize(ABI) - 1))
        return std::move(Error);
      for (auto Field : {AccountField::IsSigner, AccountField::IsWritable})
        if (auto Error = Boolean(Account.EntryOffset + FieldOffset(Field)))
          return std::move(Error);
      if (Info.Aligned) {
        if (auto Error = Boolean(Account.EntryOffset +
                                 FieldOffset(AccountField::Executable)))
          return std::move(Error);
        const auto Original =
            Account.EntryOffset + FieldOffset(AccountField::OriginalDataLen);
        if (auto Error = Zero(Original, Original + sizeof(uint32_t)))
          return std::move(Error);
      }
      const auto LengthOffset =
          Account.EntryOffset + FieldOffset(AccountField::DataLen);
      Account.DataSize =
          llvm::support::endian::read64le(Bytes.data() + LengthOffset);
      if (Account.DataSize > kMaxProgramAccountDataSize)
        return invalidInput(LengthOffset,
                            "account data length exceeds the protocol limit");
      Account.DataOffset = Cursor;
      if (auto Error = Take(Account.DataSize))
        return std::move(Error);
      if (Info.Aligned) {
        if (auto Error = Take(kMaxAccountDataIncrease))
          return std::move(Error);
        const uint64_t Padding =
            (kSerializedInputAlignment - Cursor % kSerializedInputAlignment) %
            kSerializedInputAlignment;
        if (auto Error = Take(Padding))
          return std::move(Error);
      } else {
        if (auto Error = Take(kPubkeyByteCount + 1))
          return std::move(Error);
        if (auto Error = Boolean(Cursor - 1))
          return std::move(Error);
      }
      if (auto Error = Take(sizeof(uint64_t))) // rent epoch
        return std::move(Error);
    }
    Account.EndOffset = Cursor;
    Result.Accounts.push_back(Account);
  }
  if (auto Error = Take(sizeof(uint64_t)))
    return std::move(Error);
  Result.InstructionDataSize =
      llvm::support::endian::read64le(Bytes.data() + Cursor - sizeof(uint64_t));
  if (Result.InstructionDataSize > kMaxInstructionDataSize)
    return invalidInput(Cursor - sizeof(uint64_t),
                        "instruction data length exceeds the protocol limit");
  Result.InstructionDataOffset = Cursor;
  if (auto Error = Take(Result.InstructionDataSize))
    return std::move(Error);
  Result.ProgramIDOffset = Cursor;
  if (auto Error = Take(kPubkeyByteCount))
    return std::move(Error);
  if (Cursor != Bytes.size())
    return invalidInput(Cursor,
                        "trailing bytes outside the contiguous contract");
  return Result;
}

llvm::Error neverd::sbf::validateZeroHeapWord(uint64_t MappingAddress,
                                              llvm::ArrayRef<uint8_t> Bytes) {
  if (MappingAddress != kHeapStart || Bytes.size() < sizeof(uint64_t))
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "expected a mapped word at the heap start");
  if (llvm::support::endian::read64le(Bytes.data()) != 0)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "entry heap word must be zero");
  return llvm::Error::success();
}

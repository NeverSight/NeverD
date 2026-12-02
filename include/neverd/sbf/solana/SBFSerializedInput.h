//===- SBFSerializedInput.h - Validated entrypoint input --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Validate the complete contiguous ABIv0/ABIv1 input before using its layout
/// as a conditional analysis fact. This is an explicit input contract, not a
/// guarantee inferred from the program's loader or from a successful load.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_SOLANA_SBFSERIALIZEDINPUT_H
#define NEVERD_SBF_SOLANA_SBFSERIALIZEDINPUT_H

#include "neverd/sbf/solana/SBFAccountLayout.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd::sbf {

/// Offsets are relative to kInputStart. A repeated entry occupies only its
/// duplicate record; its data range names the earlier account's bytes.
struct SerializedAccountLayout {
  uint64_t EntryOffset = 0;
  uint64_t EndOffset = 0;
  uint64_t DataOffset = 0;
  uint64_t DataSize = 0;
  std::optional<uint8_t> DuplicateIndex;
  bool operator==(const SerializedAccountLayout &) const = default;
};

/// A complete checked layout, independent of the caller's buffer lifetime.
/// It contains no account contents and grants no immutability or no-alias
/// property to later reads: guest stores and runtime calls can change input.
class SerializedInputLayout {
public:
  AccountABI abi() const { return ABI; }
  uint64_t size() const { return Size; }
  llvm::ArrayRef<SerializedAccountLayout> accounts() const { return Accounts; }
  uint64_t instructionDataOffset() const { return InstructionDataOffset; }
  uint64_t instructionDataSize() const { return InstructionDataSize; }
  uint64_t programIDOffset() const { return ProgramIDOffset; }

private:
  SerializedInputLayout() = default;
  friend llvm::Expected<SerializedInputLayout>
      validateSerializedInput(llvm::ArrayRef<uint8_t>, AccountABI);

  AccountABI ABI = AccountABI::V1;
  uint64_t Size = 0;
  std::vector<SerializedAccountLayout> Accounts;
  uint64_t InstructionDataOffset = 0;
  uint64_t InstructionDataSize = 0;
  uint64_t ProgramIDOffset = 0;
};

/// Check one whole, contiguous pre-execution serialization at kInputStart.
/// This contract excludes direct account mappings and the optional account
/// pointer trailer. Callers must select this topology explicitly. It checks
/// the serialized structure, not account ownership or transaction authority.
/// Account contents, lamports, rent epoch and realloc bytes are unconstrained.
/// Original-data-length slots and duplicate padding must be zero, as at entry.
/// No input fact is returned for a malformed or truncated buffer.
llvm::Expected<SerializedInputLayout>
validateSerializedInput(llvm::ArrayRef<uint8_t> Bytes, AccountABI ABI);

/// Check the mapped bytes starting at kHeapStart before applying the separate
/// zero-heap-word entry condition. The guest defines how it uses that word.
llvm::Error validateZeroHeapWord(uint64_t MappingAddress,
                                 llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::sbf

#endif // NEVERD_SBF_SOLANA_SBFSERIALIZEDINPUT_H

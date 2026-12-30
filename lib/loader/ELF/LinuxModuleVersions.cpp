//===- LinuxModuleVersions.cpp - Kernel module ABI versions --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux modpost emits 64-byte modversion_info records, parallel lists
/// of names and 32-bit CRCs, or both. The leading unsigned long in each
/// basic record follows the ELF word size.

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxModuleImports.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/MapVector.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/JSON.h"

namespace neverd {
namespace {
llvm::Error failure(const llvm::Twine &Text) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), Text);
}

using Bytes = llvm::ArrayRef<uint8_t>;

llvm::Expected<Bytes> versionSection(const BinaryImage &Image,
                                     llvm::StringRef Name) {
  const Section *Found = nullptr;
  for (const auto &S : Image.Sections) {
    if (S.Name != Name)
      continue;
    if (Found || S.Type != llvm::ELF::SHT_PROGBITS || S.isExecutable() ||
        S.FileSz != S.Size ||
        !rangeInBounds(S.FileOff, S.Size, Image.Raw.size()))
      return failure("invalid kernel module version section: " + Name);
    Found = &S;
  }
  if (!Found)
    return Bytes();
  return Bytes(Image.Raw).slice(Found->FileOff, Found->Size);
}

llvm::StringRef stringView(Bytes Input) {
  return {reinterpret_cast<const char *>(Input.data()), Input.size()};
}
} // namespace

llvm::Expected<LinuxModuleVersions>
linuxModuleVersions(const BinaryImage &Image, uint32_t MaxEntries) {
  if (Image.Raw.size() < llvm::ELF::EI_NIDENT ||
      Image.Raw[llvm::ELF::EI_DATA] != llvm::ELF::ELFDATA2LSB ||
      (Image.Raw[llvm::ELF::EI_CLASS] != llvm::ELF::ELFCLASS32 &&
       Image.Raw[llvm::ELF::EI_CLASS] != llvm::ELF::ELFCLASS64))
    return failure("invalid kernel module version ELF class or byte order");
  const size_t Word =
      Image.Raw[llvm::ELF::EI_CLASS] == llvm::ELF::ELFCLASS32 ? 4 : 8;
  auto Basic = versionSection(Image, "__versions");
  if (!Basic)
    return Basic.takeError();
  auto Names = versionSection(Image, "__version_ext_names");
  if (!Names)
    return Names.takeError();
  auto CRCs = versionSection(Image, "__version_ext_crcs");
  if (!CRCs)
    return CRCs.takeError();

  constexpr unsigned RecordSize = 64;
  if (Basic->size() % RecordSize || CRCs->size() % 4 ||
      Basic->size() / RecordSize > MaxEntries ||
      CRCs->size() / 4 > MaxEntries || Names->empty() != CRCs->empty() ||
      Names->size() > uint64_t(MaxEntries) * 512)
    return failure("invalid kernel module version table sizes");

  llvm::MapVector<llvm::StringRef, uint32_t> Seen;
  auto Check = [&](llvm::StringRef Name, uint64_t Version) -> llvm::Error {
    if (Name.empty() || Name.size() > 511 || !llvm::json::isUTF8(Name) ||
        Version > UINT32_MAX)
      return failure("invalid kernel module version record");
    auto [It, Added] = Seen.try_emplace(Name, uint32_t(Version));
    if (!Added && It->second != Version)
      return failure("conflicting kernel module versions: " + Name);
    return llvm::Error::success();
  };

  for (auto Data = *Basic; !Data.empty(); Data = Data.drop_front(RecordSize)) {
    const auto Record = stringView(Data.slice(Word, RecordSize - Word));
    const auto End = Record.find('\0');
    if (End == llvm::StringRef::npos)
      return failure("unterminated kernel module version name");
    const uint64_t CRC = Word == 4 ? readLE<uint32_t>(Data.data())
                                   : readLE<uint64_t>(Data.data());
    if (auto E = Check(Record.take_front(End), CRC))
      return std::move(E);
  }
  auto Remaining = stringView(*Names);
  for (auto Data = *CRCs; !Data.empty(); Data = Data.drop_front(4)) {
    const auto End = Remaining.find('\0');
    if (End == llvm::StringRef::npos)
      return failure("unterminated extended kernel module version name");
    if (auto E =
            Check(Remaining.take_front(End), readLE<uint32_t>(Data.data())))
      return std::move(E);
    Remaining = Remaining.drop_front(End + 1);
  }
  if (!Remaining.trim('\0').empty())
    return failure("extra kernel module version names");
  return Seen.takeVector();
}
} // namespace neverd

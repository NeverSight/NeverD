//===- IDADatabaseNames.cpp - Names an IDA database gives an image --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/debug/IDADatabaseNames.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/IDA/IDADatabase.h"
#include "neverd/support/FilePath.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SHA256.h"

#include <map>

namespace neverd {

llvm::Expected<std::unique_ptr<IDADatabaseNames>>
IDADatabaseNames::load(const std::filesystem::path &Path,
                       const std::filesystem::path &InputPath,
                       const BinaryImage &Img) {
  const std::string Shown = pathToUTF8(Path);
  auto Database = ida::Database::read(pathToUTF8(Path));
  if (!Database)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   Shown + ": " +
                                       llvm::toString(Database.takeError()));
  // The database must describe this very file.
  auto Recorded = Database->inputSHA256();
  if (!Recorded)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   Shown + ": " +
                                       llvm::toString(Recorded.takeError()));
  if (Recorded->empty())
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        Shown + " keeps no SHA-256 of its input, so it cannot be matched to " +
            pathToUTF8(InputPath.filename()));
  auto Input = llvm::MemoryBuffer::getFile(pathToUTF8(InputPath),
                                           /*IsText=*/false,
                                           /*RequiresNullTerminator=*/false);
  if (!Input)
    return llvm::createStringError(Input.getError(),
                                   "cannot read " + pathToUTF8(InputPath));
  const auto Digest =
      llvm::SHA256::hash(llvm::arrayRefFromStringRef((*Input)->getBuffer()));
  const std::string Actual(Digest.begin(), Digest.end());
  if (Actual != *Recorded)
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        Shown + " describes another input (SHA-256 " +
            llvm::toHex(*Recorded, /*LowerCase=*/true) + "), not " +
            pathToUTF8(InputPath.filename()) + " (" +
            llvm::toHex(Actual, /*LowerCase=*/true) + ")");

  auto Names = Database->names();
  if (!Names)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   Shown + ": " +
                                       llvm::toString(Names.takeError()));
  auto Functions = Database->functions();
  if (!Functions)
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   Shown + ": " +
                                       llvm::toString(Functions.takeError()));
  std::map<uint64_t, const std::string *> NameAt;
  for (const auto &Name : Names->Items)
    NameAt.emplace(Name.Address, &Name.Name);
  auto Context = std::unique_ptr<IDADatabaseNames>(new IDADatabaseNames());
  // A function's name, where the image maps code; a name IDA made up from
  // the address says no more than the address.
  for (const auto &Range : Functions->Items) {
    const auto Name = NameAt.find(Range.Start);
    if (Name == NameAt.end() || Name->second->empty() ||
        !Img.isCodeAddress(
            normalizeCodeAddress(Range.Start, Img.Arch, Img.Mode)) ||
        isAutomaticNameOf(*Name->second, Range.Start))
      continue;
    FunctionSym Function;
    Function.Name = *Name->second;
    Function.Addr = Range.Start;
    Function.Size = Range.End > Range.Start ? Range.End - Range.Start : 0;
    Context->Functions.emplace(Range.Start, std::move(Function));
  }
  Context->Loaded = !Context->Functions.empty();
  return std::move(Context);
}

} // namespace neverd

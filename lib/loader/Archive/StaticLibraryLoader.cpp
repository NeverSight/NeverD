//===- StaticLibraryLoader.cpp - Members of static libraries --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the member a load names out of a static library, and load it with
/// the loader of the format its own header names.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Archive/StaticLibraryLoader.h"

#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/InputDigest.h"
#include "neverd/loader/MachO/MachOLoader.h"
#include "neverd/loader/ObjectFileUtils.h"

#include "llvm/ADT/MapVector.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Object/Archive.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <system_error>

namespace neverd::archive {
namespace {

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "static library: " + Message);
}

/// Why \p M is no object file a load reads, or empty when it is one.
std::string refusal(const Member &M) {
  if (M.External)
    return "the member " + M.Key +
           " of a thin archive lives in a file of its own: load that file";
  switch (M.Kind) {
  case Contents::Object:
    return {};
  case Contents::ImportRecord:
    return "the member " + M.Key + " is an import record of " +
           (M.ImportedLibrary.empty() ? std::string("a DLL")
                                      : M.ImportedLibrary) +
           ": it names one of the DLL's exports and holds no code";
  case Contents::Intermediate:
    return "the member " + M.Key +
           " holds code a compiler has yet to translate (LLVM bitcode or an "
           "object of whole-program optimization), no machine code";
  case Contents::Other:
    break;
  }
  return "the member " + M.Key + " is no object file NeverD reads";
}

/// What \p M holds, for the row of a member that is no object file.
const char *contentsText(const Member &M) {
  if (M.External)
    return "a file of its own";
  switch (M.Kind) {
  case Contents::Object:
    return "an object file";
  case Contents::ImportRecord:
    return "an import record";
  case Contents::Intermediate:
    return "code a compiler has yet to translate";
  case Contents::Other:
    break;
  }
  return "no object file";
}

/// The member's bytes as a buffer named "library(member)", which is how
/// diagnostics name the object. An archive aligns its members to two bytes
/// only, and the object readers read fields in place: a member that starts
/// elsewhere than a boundary of the widest field is read from a copy that
/// \p Copy keeps.
llvm::MemoryBufferRef memberBuffer(const Member &M, const std::string &Name,
                                   std::unique_ptr<llvm::MemoryBuffer> &Copy) {
  if (reinterpret_cast<uintptr_t>(M.Bytes.data()) % alignof(std::max_align_t) ==
      0)
    return llvm::MemoryBufferRef(M.Bytes, Name);
  Copy = llvm::MemoryBuffer::getMemBufferCopy(M.Bytes, Name);
  return Copy->getMemBufferRef();
}

std::string memberName(llvm::MemoryBufferRef Library, const Member &M) {
  return (Library.getBufferIdentifier() + "(" + M.Name + ")").str();
}

} // namespace

llvm::Expected<BinaryImage>
StaticLibraryLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Unknown, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
StaticLibraryLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  auto Library = llvm::object::Archive::create(Buffer);
  if (!Library)
    return failure(llvm::toString(Library.takeError()));
  bool Cancelled = false;
  auto Members = listMembers(**Library, [&] {
    Cancelled = Progress.Stop && Progress.Stop(Progress.StopUser);
    return Cancelled;
  });
  if (!Members) {
    if (Cancelled) {
      llvm::consumeError(Members.takeError());
      throw LoadCancelled{};
    }
    return failure(llvm::toString(Members.takeError()));
  }
  auto Selected =
      Chosen.empty() ? soleObject(*Members) : selectMember(*Members, Chosen);
  if (!Selected)
    return failure(llvm::toString(Selected.takeError()));
  const Member &M = **Selected;
  if (const std::string Why = refusal(M); !Why.empty())
    return failure(Why);
  const std::string Name = memberName(Buffer, M);
  std::unique_ptr<llvm::MemoryBuffer> Copy;
  const llvm::MemoryBufferRef Bytes = memberBuffer(M, Name, Copy);
  std::unique_ptr<Loader> Object =
      Loader::create(magicToFormat(llvm::identify_magic(M.Bytes)));
  if (!Object)
    return failure("the member " + M.Key + " is no object file NeverD reads");
  Object->restrictFunctions(RestrictFunctionEntries);
  Object->setARMFunctionModes(ARMFunctionModes);
  Object->setReadsStaticSymbols(ReadsStaticSymbols);
  // The library's digest takes the place of the member's.
  Object->setDigestsInput(false);
  auto Image = Object->loadBufferWithProgress(Bytes, Progress);
  if (!Image)
    return Image.takeError();
  // The input is the library, whose bytes the image's digest names; its
  // member says which of the library's objects the image is.
  if (DigestsInput)
    Image->InputFileSHA256 =
        sha256(llvm::arrayRefFromStringRef(Buffer.getBuffer()), Progress);
  Image->ArchiveMember = M.Key;
  Image->ArchiveMemberOffset = M.DataOffset;
  return Image;
}

void StaticLibraryLoader::identify(llvm::MemoryBufferRef Buffer,
                                   std::vector<LoadCandidate> &Rows) {
  // A library whose members cannot be read, or that has none, is one row
  // that says so.
  const auto Unreadable = [&](std::string Reason) {
    LoadCandidate Row;
    Row.Row = LoadRow::StaticLibrary;
    Row.First = true;
    Row.Description = getLoadRowText(LoadRow::StaticLibrary).str();
    Row.Reason = std::move(Reason);
    Rows.push_back(std::move(Row));
  };
  const auto Malformed = [&](llvm::Error Error) {
    Unreadable(llvm::formatv(getLoadReasonText(LoadReason::Malformed).data(),
                             llvm::toString(std::move(Error)))
                   .str());
  };
  auto Library = llvm::object::Archive::create(Buffer);
  if (!Library)
    return Malformed(Library.takeError());
  auto Members = listMembers(**Library);
  if (!Members)
    return Malformed(Members.takeError());
  if (Members->empty())
    return Unreadable("the static library holds no members");
  // The import records of each DLL make one row, as an import library can
  // name thousands of exports.
  llvm::MapVector<llvm::StringRef, unsigned> Imports;
  for (const Member &M : *Members) {
    if (M.Kind == Contents::ImportRecord && !M.External) {
      ++Imports[M.ImportedLibrary];
      continue;
    }
    std::vector<LoadCandidate> Inner;
    if (M.Kind == Contents::Object && !M.External) {
      const std::string Name = memberName(Buffer, M);
      std::unique_ptr<llvm::MemoryBuffer> Copy;
      const llvm::MemoryBufferRef Bytes = memberBuffer(M, Name, Copy);
      switch (magicToFormat(llvm::identify_magic(M.Bytes))) {
      case BinaryFormat::ELF:
        ELFLoader::identify(Bytes, Inner);
        break;
      case BinaryFormat::COFF:
        COFFLoader::identify(Bytes, Inner);
        break;
      case BinaryFormat::MachO:
        MachOLoader::identify(Bytes, Inner);
        break;
      default:
        break;
      }
    }
    if (Inner.empty()) {
      LoadCandidate Row;
      Row.Description = contentsText(M);
      Row.Reason = refusal(M);
      if (Row.Reason.empty())
        Row.Reason = "the member " + M.Key + " is no object file NeverD reads";
      Inner.push_back(std::move(Row));
    }
    // A member whose name another shares shows its id after its name.
    const std::string Label =
        M.Key == M.Name ? M.Name : M.Name + " (" + M.Key + ")";
    for (LoadCandidate &Row : Inner) {
      Row.Row = LoadRow::ArchiveMember;
      Row.First = true;
      Row.ArchiveMember = M.Key;
      Row.Description =
          llvm::formatv(getLoadRowText(LoadRow::ArchiveMember).data(), Label,
                        Row.Description)
              .str();
      Rows.push_back(std::move(Row));
    }
  }
  for (const auto &[Library, Count] : Imports) {
    LoadCandidate Row;
    Row.Row = LoadRow::ImportLibrary;
    Row.Format = BinaryFormat::COFF;
    Row.First = true;
    Row.Description =
        llvm::formatv(getLoadRowText(LoadRow::ImportLibrary).data(),
                      Library.empty() ? llvm::StringRef("a DLL") : Library,
                      Count)
            .str();
    Row.Reason = "its records name the exports of a DLL and hold no code: "
                 "load the DLL";
    Rows.push_back(std::move(Row));
  }
}

} // namespace neverd::archive

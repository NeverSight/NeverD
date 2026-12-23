//===- StaticLibraryLoader.h - Members of static libraries ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Load a member of a static library as its own format's loader loads the
/// object file: the member the load names, or the library's only object
/// file when it names none. The image's input stays the library: its digest
/// is the library's, and its member says which of the library's objects its
/// addresses describe.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ARCHIVE_STATICLIBRARYLOADER_H
#define NEVERD_LOADER_ARCHIVE_STATICLIBRARYLOADER_H

#include "neverd/loader/Archive/StaticLibrary.h"
#include "neverd/loader/BinaryImage.h"

#include <vector>

namespace neverd::archive {

class StaticLibraryLoader final : public Loader {
public:
  /// The member the next load reads; empty reads the only object file.
  void setMember(MemberChoice Choice) { Chosen = std::move(Choice); }

  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;

  /// A load row for each member of the library \p Buffer, after \p Rows:
  /// its object's rows as its own format's loader identifies them, named by
  /// the member, and one row for the records of an import library.
  static void identify(llvm::MemoryBufferRef Buffer,
                       std::vector<LoadCandidate> &Rows);

private:
  MemberChoice Chosen;
};

} // namespace neverd::archive

#endif // NEVERD_LOADER_ARCHIVE_STATICLIBRARYLOADER_H

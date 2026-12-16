//===- IDADatabaseNames.h - Names an IDA database gives an image -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The function names an IDA 9 database gives the image it describes, read
/// without IDA, as debug information of names alone: they rank after a PDB or
/// DWARF and a linker MAP, and fill the addresses those leave unnamed.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_IDADATABASENAMES_H
#define NEVERD_DEBUG_IDADATABASENAMES_H

#include "neverd/debug/MapDebugContextBase.h"

#include "llvm/Support/Error.h"

#include <filesystem>
#include <memory>

namespace neverd {

class BinaryImage;

class IDADatabaseNames : public MapDebugContextBase {
public:
  /// The names of the functions the IDA 9 database at \p Path states where
  /// \p Img maps them, once the database's record of its input's SHA-256 is
  /// that of the file at \p InputPath. Fails clearly for any other database,
  /// one that keeps no SHA-256 of its input, or one of another input.
  static llvm::Expected<std::unique_ptr<IDADatabaseNames>>
  load(const std::filesystem::path &Path,
       const std::filesystem::path &InputPath, const BinaryImage &Img);
};

} // namespace neverd

#endif // NEVERD_DEBUG_IDADATABASENAMES_H

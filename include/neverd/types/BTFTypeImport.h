//===- BTFTypeImport.h - Linux kernel local types --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TYPES_BTFTYPEIMPORT_H
#define NEVERD_TYPES_BTFTYPEIMPORT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::types {
class TypeLibrary;

struct BTFTypeImportStats {
  unsigned Structs = 0;
  unsigned Unions = 0;
  unsigned Enums = 0;
  unsigned DeclaredOnly = 0;
  std::vector<std::string> Skipped;
  std::vector<std::string> Conflicts;
};

/// Import a little-endian .BTF section, or locate it inside a recognized
/// flat Image. A flat image with no BTF leaves the library unchanged. Decode
/// IDs against this table alone; the caller supplies a fresh program library.
llvm::Expected<BTFTypeImportStats> importBTFTypes(llvm::ArrayRef<uint8_t> Bytes,
                                                  TypeLibrary &Into,
                                                  bool FlatImage);

} // namespace neverd::types

#endif // NEVERD_TYPES_BTFTYPEIMPORT_H

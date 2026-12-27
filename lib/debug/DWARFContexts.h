//===- DWARFContexts.h - DWARF at the addresses of an image -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Opens an object file's DWARF so that its addresses are those of the image
/// a load makes of the file.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_DWARFCONTEXTS_H
#define NEVERD_LIB_DEBUG_DWARFCONTEXTS_H

#include "neverd/Common.h"

#include <memory>
#include <vector>

namespace llvm {
class DWARFContext;
namespace object {
class ObjectFile;
} // namespace object
} // namespace llvm

namespace neverd {

/// The address each section of \p Object has in its image, by index, where
/// \p Object is a relocatable ELF object; empty for any other file, whose
/// sections state their addresses.
std::vector<va_t>
loadedSectionAddresses(const llvm::object::ObjectFile &Object);

/// The DWARF of \p Object with the addresses of its image.  Every section of a
/// relocatable object starts at zero in the file, so functions in sections of
/// their own would all lie at the same address.
std::unique_ptr<llvm::DWARFContext>
openDWARF(const llvm::object::ObjectFile &Object);

} // namespace neverd

#endif // NEVERD_LIB_DEBUG_DWARFCONTEXTS_H

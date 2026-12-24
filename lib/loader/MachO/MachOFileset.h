//===- MachOFileset.h - Images of a Mach-O file set ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A Mach-O file set (MH_FILESET), as Apple's kernel collections are: a
/// file of Mach-O images, each named by an LC_FILESET_ENTRY that gives its
/// id, its address and the file offset of its header. Each image's file
/// offsets count from the start of the file, so LLVM reads one at its
/// header's offset as it reads any Mach-O file. A base kernel collection
/// keeps the chained fixups of every image in its own top-level
/// LC_DYLD_CHAINED_FIXUPS, of the kernel cache pointer formats.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_MACHO_MACHOFILESET_H
#define NEVERD_LIB_LOADER_MACHO_MACHOFILESET_H

#include "neverd/Common.h"
#include "neverd/loader/Archive/MemberChoice.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace llvm::object {
class MachOObjectFile;
} // namespace llvm::object

namespace neverd {
struct BinaryImage;

namespace macho_loader {

/// An image of a Mach-O file set, as its LC_FILESET_ENTRY names it.
struct FilesetEntry {
  std::string Id;
  uint64_t VMAddr = 0;
  uint64_t FileOff = 0;
};

/// Whether \p Obj is a Mach-O file set.
bool isFileset(const llvm::object::MachOObjectFile &Obj);

/// The images a file set's LC_FILESET_ENTRY commands name, in their order;
/// an error for a command that names its id outside itself, or a header
/// outside the file.
llvm::Expected<std::vector<FilesetEntry>>
filesetEntries(const llvm::object::MachOObjectFile &Obj);

/// The image \p Choice names: by its id, or by its position. An error that
/// lists the ids where none, or more than one, has the id it names.
llvm::Expected<FilesetEntry>
chooseFilesetEntry(llvm::ArrayRef<FilesetEntry> Entries,
                   const archive::MemberChoice &Choice);

/// Applies the chained fixups that the file set \p Collection keeps for its
/// images to the pointers of the image \p Img loads from it, whose bytes
/// are the file's, \p File. A kernel cache pointer of
/// DYLD_CHAINED_PTR_64_KERNEL_CACHE (stride 4) or
/// DYLD_CHAINED_PTR_X86_64_KERNEL_CACHE (stride 1) holds its target as an
/// offset from the lowest address of a collection, which its level names;
/// level 0, the base kernel collection, is this one. A chain is walked
/// through the file, as it runs across the images, and only the pointers
/// inside \p Img's segments are applied. An error for a malformed table, a
/// pointer format of no kernel cache, or a pointer into another collection.
llvm::Error
applyKernelCollectionFixups(const llvm::object::MachOObjectFile &Collection,
                            llvm::ArrayRef<uint8_t> File, BinaryImage &Img);

} // namespace macho_loader
} // namespace neverd

#endif // NEVERD_LIB_LOADER_MACHO_MACHOFILESET_H

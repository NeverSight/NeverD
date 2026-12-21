//===- XBEModule.h - The structure of an original Xbox executable -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read an XBE image, the executable of the original Xbox: the header that
/// names the address the image is mapped at and how much of the file is its
/// headers, the sections the system maps from the file, the certificate
/// that names the title, and the table of the kernel's routines the image
/// calls, each by its ordinal, which the system fills with their addresses.
/// The entry and the table's address are kept XOR-ed with a key of the kind
/// of console the image was built for; the reader recovers them under the
/// one key that makes the entry an address of executable code and the
/// table a table of ordinals that ends. Every offset, count and address the
/// file gives is checked against the bytes it holds; an image the file does
/// not hold whole, or that no one key reads, fails to read.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_XBE_XBEMODULE_H
#define NEVERD_LOADER_XBE_XBEMODULE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::xbe {

/// The kind of console whose key an image's entry and kernel table are kept
/// under.
enum class KeySet : uint8_t { Retail, Debug, Chihiro, Beta };

/// The name of \p Keys as a listing gives it (`retail`, `debug`).
llvm::StringRef keySetName(KeySet Keys);

/// The flags of a section header.
namespace section_flags {
inline constexpr uint32_t Writable = 0x01;
inline constexpr uint32_t Preload = 0x02;
inline constexpr uint32_t Executable = 0x04;
inline constexpr uint32_t InsertedFile = 0x08;
inline constexpr uint32_t HeadPageReadOnly = 0x10;
inline constexpr uint32_t TailPageReadOnly = 0x20;
} // namespace section_flags

struct Section {
  std::string Name;
  uint32_t Flags = 0;
  uint32_t VirtualAddress = 0;
  uint32_t VirtualSize = 0;
  /// Where the file holds the section's bytes, and how many it holds; the
  /// system fills the rest of the section with zeros.
  uint32_t RawAddress = 0;
  uint32_t RawSize = 0;
  bool contains(uint32_t Address) const {
    return Address >= VirtualAddress && Address - VirtualAddress < VirtualSize;
  }
};

/// A routine of the kernel the image calls: the slot the system writes its
/// address into, and its ordinal among the kernel's exports.
struct KernelImport {
  uint32_t Slot = 0;
  uint16_t Ordinal = 0;
};

struct Module {
  uint32_t Base = 0;
  /// The bytes from the start of the file that the system maps at Base: the
  /// header and the tables it names.
  uint32_t HeadersSize = 0;
  uint32_t ImageSize = 0;
  uint32_t TimeDateStamp = 0;
  /// Where execution starts, and the key it and the kernel table were kept
  /// under.
  uint32_t Entry = 0;
  KeySet Keys = KeySet::Retail;
  /// The address of the TLS directory, zero for none.
  uint32_t TLSDirectory = 0;
  uint32_t TitleID = 0;
  /// The title the certificate names, in UTF-8.
  std::string TitleName;
  std::vector<Section> Sections;
  /// The kernel table's address and its routines, in the table's order.
  uint32_t KernelTable = 0;
  std::vector<KernelImport> KernelImports;
};

/// The module that exports the routines a kernel table names.
inline constexpr llvm::StringLiteral kKernelModule = "xboxkrnl.exe";

/// Whether \p Bytes start with the magic of an XBE header ("XBEH").
bool hasXBEHeader(llvm::ArrayRef<uint8_t> Bytes);

/// Read the XBE image \p Bytes.
llvm::Expected<Module> readXBE(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::xbe

#endif // NEVERD_LOADER_XBE_XBEMODULE_H

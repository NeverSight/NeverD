//===- PEResources.h - The resources of a PE image -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The resources of a PE image, as Microsoft's PE format specification and
/// the Win32 resource formats lay them out: a tree of type, name and
/// language under the resource directory, whose leaves give each
/// resource's data by RVA, and the decoders of the kinds whose text a
/// reader looks for: version information (VS_VERSIONINFO), string tables
/// (RT_STRING, sixteen counted UTF-16 strings a block) and message tables
/// (MESSAGE_RESOURCE_DATA).
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_COFF_PERESOURCES_H
#define NEVERD_LIB_LOADER_COFF_PERESOURCES_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace llvm::object {
class COFFObjectFile;
} // namespace llvm::object

namespace neverd::coff_loader {

/// A level's key in the resource tree: a number, or a name.
struct ResourceKey {
  std::optional<uint32_t> Id;
  std::string Name; // UTF-8, where the key is a name
  std::string text() const;
};

/// A resource: its type, name and language, and where its data lies.
struct ResourceLeaf {
  ResourceKey Type, Name, Language;
  uint32_t DataRVA = 0;
  uint32_t Size = 0;
  uint32_t CodePage = 0;
};

/// The name of the predefined resource type \p Id (RT_VERSION is
/// "VERSION"), or an empty name.
llvm::StringRef resourceTypeName(uint32_t Id);

/// The resources the image's resource directory lists, in its order, at
/// most \p MaxEntries directory entries read; none where the image has no
/// resource directory. An error for a tree that leaves its section, nests
/// deeper than type, name and language, or names a subdirectory twice.
llvm::Expected<std::vector<ResourceLeaf>>
readResources(const llvm::object::COFFObjectFile &Obj, unsigned MaxEntries);

/// The fixed part of version information (VS_FIXEDFILEINFO).
struct FixedFileInfo {
  // Relative to the start of the decoded version resource.
  uint32_t FileVersionOffset = 0, ProductVersionOffset = 0;
  uint32_t FileVersionMS = 0, FileVersionLS = 0;
  uint32_t ProductVersionMS = 0, ProductVersionLS = 0;
  uint32_t FileFlagsMask = 0, FileFlags = 0, FileOS = 0, FileType = 0,
           FileSubtype = 0;
};

/// A string of version information, in the table of a language and code
/// page (StringTable, as "040904B0").
struct VersionString {
  std::string Table, Key, Value;
};

struct VersionInfo {
  std::optional<FixedFileInfo> Fixed;
  std::vector<VersionString> Strings;
  /// The language and code page pairs VarFileInfo's Translation names.
  std::vector<std::pair<uint16_t, uint16_t>> Translations;
};

/// The version information a VS_VERSIONINFO resource holds; an error for a
/// block that leaves its parent or a fixed part of no known signature.
llvm::Expected<VersionInfo> decodeVersionInfo(llvm::ArrayRef<uint8_t> Bytes);

/// The strings a string table block holds, by their ids: block \p Block
/// holds ids (Block - 1) * 16 to (Block - 1) * 16 + 15; an empty string is
/// none. An error for a block whose strings run past its data.
llvm::Expected<std::vector<std::pair<uint32_t, std::string>>>
decodeStringTable(uint32_t Block, llvm::ArrayRef<uint8_t> Bytes);

/// The messages a message table holds, by their ids, at most \p MaxEntries;
/// an error for a block or an entry that leaves the data.
llvm::Expected<std::vector<std::pair<uint32_t, std::string>>>
decodeMessageTable(llvm::ArrayRef<uint8_t> Bytes, unsigned MaxEntries);

/// A control of a dialog template: its id, its window class (a predefined
/// class's name, as "Button", or the name the template gives) and text.
struct DialogControl {
  uint32_t Id = 0;
  std::string Class, Text;
  uint32_t Style = 0;
  int16_t X = 0, Y = 0, Width = 0, Height = 0;
};

/// A dialog template, DLGTEMPLATE or DLGTEMPLATEEX.
struct Dialog {
  bool Extended = false;
  uint32_t Style = 0;
  int16_t X = 0, Y = 0, Width = 0, Height = 0;
  std::string Menu, Class, Title, Font;
  std::vector<DialogControl> Controls;
};

/// The dialog an RT_DIALOG resource holds, at most \p MaxControls of its
/// controls; an error for a template that runs past its data.
llvm::Expected<Dialog> decodeDialog(llvm::ArrayRef<uint8_t> Bytes,
                                    unsigned MaxControls);

/// An item of a menu: its path from the menu's top (" > " between the
/// levels), its id where it has one, and whether it opens a submenu.
struct MenuItem {
  std::string Path;
  std::optional<uint32_t> Id;
  bool Popup = false;
  bool Separator = false;
};

/// The items an RT_MENU resource holds, MENUHEADER's or MENUEX's, at most
/// \p MaxItems, nested at most \p MaxDepth deep; an error for a menu that
/// runs past its data.
llvm::Expected<std::vector<MenuItem>>
decodeMenu(llvm::ArrayRef<uint8_t> Bytes, unsigned MaxItems, unsigned MaxDepth);

/// An entry of an accelerator table: its flags (FVIRTKEY, FSHIFT,
/// FCONTROL, FALT), its key and the command id it sends.
struct Accelerator {
  uint16_t Flags = 0, Key = 0, Id = 0;
};

/// The entries an RT_ACCELERATOR resource holds, to the one its end flag
/// marks; an error for a table with no end.
llvm::Expected<std::vector<Accelerator>>
decodeAccelerators(llvm::ArrayRef<uint8_t> Bytes);

} // namespace neverd::coff_loader

#endif // NEVERD_LIB_LOADER_COFF_PERESOURCES_H

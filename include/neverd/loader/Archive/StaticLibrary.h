//===- StaticLibrary.h - Members of static libraries ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The members of a static library, an archive of object files: a GNU or
/// BSD `.a` file, a Windows `.lib` file of objects or of import records, or
/// a thin archive whose members are files of their own. A load and an
/// inspection choose a member the same way: by its name, by its id, which
/// stays apart when two members share a name, or by its position.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ARCHIVE_STATICLIBRARY_H
#define NEVERD_LOADER_ARCHIVE_STATICLIBRARY_H

#include "neverd/loader/Archive/MemberChoice.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace llvm::object {
class Archive;
} // namespace llvm::object

namespace neverd::archive {

/// The choice \p Value states: a nonempty name or id, or a position; none
/// for any other value.
std::optional<MemberChoice> parseMemberChoice(const llvm::json::Value &Value);

/// \p Choice as load options and inspection requests spell it.
llvm::json::Value memberChoiceJSON(const MemberChoice &Choice);

/// The id of the member whose header starts at \p HeaderOffset.
std::string memberID(uint64_t HeaderOffset);

/// Whether \p Bytes start as a static library: a GNU or BSD archive, a thin
/// one, or an AIX big archive.
bool hasArchiveMagic(llvm::StringRef Bytes);

/// What a member holds, by the magic its bytes start with.
enum class Contents : uint8_t {
  /// An ELF, COFF or Mach-O file, whose own loader reads it.
  Object,
  /// A record of an import library that names one export of a DLL.
  ImportRecord,
  /// Code a compiler has yet to translate, as LLVM bitcode or an object of
  /// whole-program optimization.
  Intermediate,
  /// Bytes of no format NeverD loads, as a text file.
  Other,
};

struct Member {
  std::string Name;
  /// How load rows and projects name it: its name, or its id when another
  /// member has the same name.
  std::string Key;
  uint64_t HeaderOffset = 0;
  /// Where its bytes start in the file and how many there are; a member of
  /// a thin archive lives in its own file, and has no bytes in this one.
  uint64_t DataOffset = 0;
  uint64_t Size = 0;
  bool External = false;
  Contents Kind = Contents::Other;
  /// The DLL an import record names.
  std::string ImportedLibrary;
  /// The member's bytes, in the library's.
  llvm::StringRef Bytes;
};

/// Every member of \p Library in file order; the library's symbol and name
/// tables are no members. \p Stop, when it returns true, ends the reading
/// with operation_canceled.
llvm::Expected<std::vector<Member>>
listMembers(const llvm::object::Archive &Library,
            llvm::function_ref<bool()> Stop = {});

/// The member \p Choice names in \p Members. A name two members share
/// chooses neither: their ids or positions tell them apart.
llvm::Expected<const Member *> selectMember(llvm::ArrayRef<Member> Members,
                                            const MemberChoice &Choice);

/// The member a load reads when it names none: the only object of
/// \p Members, which fails to choose when there are more or none.
llvm::Expected<const Member *> soleObject(llvm::ArrayRef<Member> Members);

/// The member of \p Members whose definition of \p Symbol the symbol table of
/// \p Library names, as a linker picks the member that resolves a symbol: the
/// first the table lists. Mach-O objects and those of 32-bit Windows name a
/// C function with an underscore before its name, which a symbol without one
/// also finds. None when the table names no member for it.
llvm::Expected<const Member *>
memberDefining(const llvm::object::Archive &Library,
               llvm::ArrayRef<Member> Members, llvm::StringRef Symbol);

} // namespace neverd::archive

#endif // NEVERD_LOADER_ARCHIVE_STATICLIBRARY_H

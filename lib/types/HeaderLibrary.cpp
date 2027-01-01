//===- HeaderLibrary.cpp - Type libraries of system headers ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/types/HeaderLibrary.h"

#include "CTypeParser.h"

#include "neverd/support/Parallel.h"
#include "neverd/types/TypeLayout.h"
#include "neverd/types/TypeRender.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSet.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::types {
/// lib/types/headers/<File>.h, as the build embeds it, each in a unit of its
/// own (HeaderLibrarySource.cpp.in).
namespace header_sources {
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling)            \
  extern const unsigned char File[];                                           \
  extern const std::size_t File##Size;                                         \
  extern const unsigned char File##Supplement[];                               \
  extern const std::size_t File##SupplementSize;
#include "neverd/types/HeaderLibraries.def"
} // namespace header_sources

namespace {

constexpr size_t LibraryCount = 0
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling) +1
#include "neverd/types/HeaderLibraries.def"
    ;

/// A library read once, with what reading it met.
struct Read {
  std::once_flag Once;
  std::optional<TypeLibrary> Types;
  std::string Error;
};

/// Never destroyed: every session shares these immutable libraries until the
/// process ends, and tearing them down at exit only costs time.
std::array<Read, LibraryCount> &reads() {
  static auto *All = new std::array<Read, LibraryCount>;
  return *All;
}

bool hasOrdinaryTypeName(const LocalType &Type) {
  return Type.Kind == TypeKind::Typedef || Type.Kind == TypeKind::Function ||
         Type.TypedefNamed;
}

/// The program's record \p Own with the member names \p Header, a system's
/// record of the same name, has; null where the two differ in more than that.
///
/// A C library hides the members a standard does not list from a program that
/// asks for that standard alone, by a name reserved to it: glibc and musl call
/// `tm_gmtoff` `__tm_gmtoff` there. It is one record, which a unit can only
/// take from the header it includes, and the unit asks the header for every
/// member (`_GNU_SOURCE`).
std::shared_ptr<const RecordDef>
withHeaderMemberNames(const TypeLibrary &Library, const LocalType &Own,
                      const TypeLibrary &Headers, const LocalType &Header) {
  if (Own.Kind != Header.Kind || !Own.Record || !Header.Record ||
      !Own.Record->Defined || !Header.Record->Defined ||
      Own.Record->Size != Header.Record->Size ||
      Own.Record->Members.size() != Header.Record->Members.size())
    return nullptr;
  bool Hidden = false;
  for (const auto &[Member, Theirs] :
       llvm::zip_equal(Own.Record->Members, Header.Record->Members)) {
    if (Member.BitOffset != Theirs.BitOffset ||
        Member.BitWidth != Theirs.BitWidth)
      return nullptr;
    if (Member.Name == Theirs.Name)
      continue;
    llvm::StringRef Name = Member.Name;
    if (!Name.consume_front("__") || Name.empty() || Name != Theirs.Name ||
        !Member.Type || !Theirs.Type ||
        Library.sizeOf(*Member.Type) != Headers.sizeOf(*Theirs.Type))
      return nullptr;
    Hidden = true;
  }
  if (!Hidden)
    return nullptr;
  auto Record = std::make_shared<RecordDef>(*Own.Record);
  for (auto &&[Member, Theirs] :
       llvm::zip_equal(Record->Members, Header.Record->Members))
    Member.Name = Theirs.Name;
  return Record;
}

/// Compare a named dependency without allocating shared expressions for each
/// size/alignment query. Each library still resolves the name under its own
/// definitions, and a missing declaration retains its absent size/alignment.
bool sameNamedLayout(const TypeLibrary &Library, const TypeLibrary &Headers,
                     llvm::StringRef Name) {
  const LocalType *Own = Library.find(Name);
  const LocalType *Header = Headers.find(Name);
  const TypeExpr OwnRef{.Kind = TypeExprKind::Named,
                        .Name = Name.str(),
                        .NamedKind = Own ? Own->Kind : TypeKind::Struct};
  const TypeExpr HeaderRef{.Kind = TypeExprKind::Named,
                           .Name = Name.str(),
                           .NamedKind =
                               Header ? Header->Kind : TypeKind::Struct};
  return (Own ? Library.sizeOf(OwnRef) : std::nullopt) ==
             (Header ? Headers.sizeOf(HeaderRef) : std::nullopt) &&
         (Own ? Library.alignOf(OwnRef) : 0) ==
             (Header ? Headers.alignOf(HeaderRef) : 0);
}

llvm::StringRef supplementSource(HeaderLibrary Library) {
  switch (Library) {
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling)            \
  case HeaderLibrary::Id:                                                      \
    return llvm::StringRef(                                                    \
        reinterpret_cast<const char *>(header_sources::File##Supplement + 1),  \
        header_sources::File##SupplementSize);
#include "neverd/types/HeaderLibraries.def"
  }
  return {};
}

} // namespace

DataModel headerLibraryModel(HeaderLibrary Library) {
  switch (Library) {
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling)            \
  case HeaderLibrary::Id:                                                      \
    return DataModel::Model;
#include "neverd/types/HeaderLibraries.def"
  }
  return DataModel::LLP64;
}

RecordABI headerLibraryRecordABI(HeaderLibrary Library) {
  switch (Library) {
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling)            \
  case HeaderLibrary::Id:                                                      \
    return RecordABI::ABI;
#include "neverd/types/HeaderLibraries.def"
  }
  return RecordABI::Microsoft;
}

std::optional<HeaderImageKind> peHeaderImageKind(uint16_t Subsystem) {
  switch (Subsystem) {
#define NEVERD_HEADER_PE_SUBSYSTEM(Subsystem, Kind)                            \
  case Subsystem:                                                              \
    return HeaderImageKind::Kind;
#include "neverd/types/HeaderLibraryImages.def"
  }
  return std::nullopt;
}

std::vector<HeaderLibrary> imageHeaderLibraries(HeaderImageKind Kind,
                                                Arch Machine) {
  std::vector<HeaderLibrary> Libraries;
#define NEVERD_HEADER_LIBRARY_IMAGE(ImageKind, Target, Library)                \
  if (Kind == HeaderImageKind::ImageKind && Machine == Arch::Target &&         \
      llvm::find(Libraries, HeaderLibrary::Library) == Libraries.end())        \
    Libraries.push_back(HeaderLibrary::Library);
#include "neverd/types/HeaderLibraryImages.def"
  return Libraries;
}

llvm::StringRef headerLibraryName(HeaderLibrary Library) {
  switch (Library) {
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling)            \
  case HeaderLibrary::Id:                                                      \
    return Name;
#include "neverd/types/HeaderLibraries.def"
  }
  return "";
}

std::optional<HeaderLibrary> headerLibraryNamed(llvm::StringRef Name) {
#define NEVERD_HEADER_LIBRARY(Id, Spelled, File, Model, ABI, Spelling)         \
  if (Name == Spelled)                                                         \
    return HeaderLibrary::Id;
#include "neverd/types/HeaderLibraries.def"
  return std::nullopt;
}

std::optional<HeaderSystem> headerLibrarySystem(HeaderLibrary Library) {
  const auto system = [](llvm::StringRef Kind) -> std::optional<HeaderSystem> {
#define NEVERD_HEADER_SYSTEM(Id, Name, Platform, Test, Probe, Feature,         \
                             Configured)                                       \
  if (Kind == #Id)                                                             \
    return HeaderSystem{Name, Platform, {}, Test, Probe, Feature, Configured};
#include "neverd/types/HeaderLibrarySystems.def"
    return std::nullopt;
  };
  const auto arch = [](llvm::StringRef Arch) -> llvm::StringRef {
#define NEVERD_HEADER_SYSTEM_ARCH(Id, Test)                                    \
  if (Arch == #Id)                                                             \
    return Test;
#include "neverd/types/HeaderLibrarySystems.def"
    return {};
  };
#define NEVERD_HEADER_LIBRARY_IMAGE(Kind, Target, Image)                       \
  if (Library == HeaderLibrary::Image)                                         \
    if (std::optional<HeaderSystem> Found = system(#Kind)) {                   \
      Found->Arch = arch(#Target);                                             \
      if (!Found->Arch.empty())                                                \
        return Found;                                                          \
    }
#include "neverd/types/HeaderLibraryImages.def"
  return std::nullopt;
}

llvm::StringRef headerLibrarySource(HeaderLibrary Library) {
  switch (Library) {
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling)            \
  case HeaderLibrary::Id:                                                      \
    return llvm::StringRef(                                                    \
        reinterpret_cast<const char *>(header_sources::File),                  \
        header_sources::File##Size);
#include "neverd/types/HeaderLibraries.def"
  }
  return "";
}

BuiltinSpelling headerLibrarySpelling(HeaderLibrary Library) {
  switch (Library) {
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling)            \
  case HeaderLibrary::Id:                                                      \
    return BuiltinSpelling::Spelling;
#include "neverd/types/HeaderLibraries.def"
  }
  return BuiltinSpelling::Portable;
}

const TypeLibrary *headerLibrary(HeaderLibrary Library, std::string *Error) {
  Read &Entry = reads()[size_t(Library)];
  std::call_once(Entry.Once, [&] {
    TypeLibrary Types(headerLibraryModel(Library));
    Types.setRecordABI(headerLibraryRecordABI(Library));
    const auto Primary = headerLibrarySource(Library);
    const auto Extra = supplementSource(Library);
    TypeLibrary Supplement(headerLibraryModel(Library));
    Supplement.setRecordABI(headerLibraryRecordABI(Library));
    std::optional<SourceProblem> PrimaryError, SupplementError;
    if (Extra.empty()) {
      PrimaryError = readFreshHeader(Primary, Types);
    } else {
      // The providers are parsed in independent type libraries before merging.
      const std::vector<uint64_t> Sizes{Primary.size(), Extra.size()};
      parallelForEachWeighted(
          Sizes,
          [&](auto Claim, size_t Count) {
            for (size_t I = Claim(); I < Count; I = Claim()) {
              if (I == 0)
                PrimaryError = readFreshHeader(Primary, Types);
              else
                SupplementError = readFreshHeader(Extra, Supplement);
            }
          },
          Sizes.size());
    }
    if (PrimaryError) {
      const SourceProblem &First = *PrimaryError;
      Entry.Error = headerLibraryName(Library).str() + ":" +
                    std::to_string(First.Line) + ":" +
                    std::to_string(First.Column) + ": " + First.Message;
      return;
    }
    if (!Extra.empty()) {
      if (SupplementError) {
        Entry.Error = headerLibraryName(Library).str() +
                      " supplement: " + SupplementError->Message;
        return;
      }
      // Official declarations own every existing name. Compatibility sources
      // supply missing names only, with the same layout checks used when a
      // program's own debug types override a system library.
      mergeHeaderTypes(Types, Supplement);
    }
    Entry.Types = std::move(Types);
  });
  if (!Entry.Types && Error)
    *Error = Entry.Error;
  return Entry.Types ? &*Entry.Types : nullptr;
}

bool TypeLibrary::shareHeaderDefinitions(const TypeLibrary &Headers) {
  // A removed type leaves an ordinal behind. A trial must journal each
  // change, and definitions from other origins must be relabelled.
  if (Tried || Headers.Tried || !ByOrdinal.empty() || !Prototypes.empty() ||
      Model != Headers.Model || ABI != Headers.ABI ||
      Headers.ByOrdinal.size() != Headers.size() ||
      !llvm::all_of(Headers.ByOrdinal, [](const auto &Type) {
        return Type && Type->Origin == TypeOrigin::Header;
      }))
    return false;
  ByName = Headers.ByName;
  ByOrdinal = Headers.ByOrdinal;
  return true;
}

HeaderMerge mergeHeaderTypes(TypeLibrary &Library, const TypeLibrary &Headers,
                             std::optional<HeaderLibrary> Provider) {
  // An empty destination with the same layout rules receives every definition
  // unchanged except for its origin. No program override can change a layout
  // or remove a dependency. Prototype name checks still apply below, including
  // dependencies missing from the headers themselves.
  const bool CopiesHeaderLayout = Library.size() == 0 &&
                                  Library.prototypes().empty() &&
                                  Library.dataModel() == Headers.dataModel() &&
                                  Library.recordABI() == Headers.recordABI();
  HeaderMerge Merge;
  // Reuse the provider's ordinal list for the dependency pass. Its types
  // own the names throughout the merge, including when a definition in
  // the destination is replaced by a forward declaration.
  const bool Shared =
      CopiesHeaderLayout && Library.shareHeaderDefinitions(Headers);
  auto Added = Shared ? std::vector<const LocalType *>() : Headers.types();
  llvm::StringSet<> Gone;
  for (const LocalType *Type : Added) {
    if (const LocalType *Own =
            CopiesHeaderLayout ? nullptr : Library.find(Type->Name)) {
      // What the user declared keeps the names the user gave.
      if (Own->Origin == TypeOrigin::DWARF || Own->Origin == TypeOrigin::PDB)
        if (auto Record =
                withHeaderMemberNames(Library, *Own, Headers, *Type)) {
          LocalType Named = *Own;
          Named.Record = std::move(Record);
          Library.define(std::move(Named));
        }
      continue;
    }
    LocalType Copy = *Type;
    if (!CopiesHeaderLayout && Library.findPrototype(Type->Name) &&
        hasOrdinaryTypeName(*Type)) {
      if (Type->Kind == TypeKind::Typedef || Type->Kind == TypeKind::Function) {
        Gone.insert(Type->Name);
        Merge.Conflicts.push_back(Type->Name);
        continue;
      }
      // Keep a record or enum tag, but not a same-named typedef that would
      // redeclare the primary function in C's ordinary identifier namespace.
      Copy.TypedefNamed = false;
    }
    Copy.Origin = TypeOrigin::Header;
    // ntifs.h uses the opaque kernel prefix for these executive pointers;
    // wdm.h/ntddk.h also declare their executive names. A program PDB can
    // supply the complete executive record, including that same prefix.
    // Keep this Windows provider fact out of generic name-based merging.
    if (Provider == HeaderLibrary::WindowsKernelX64 ||
        Provider == HeaderLibrary::WindowsKernelX86 ||
        Provider == HeaderLibrary::WindowsKernelARM64) {
      struct Alias {
        llvm::StringRef Name;
        llvm::StringRef Prefix;
        llvm::StringRef Record;
      };
      for (const Alias &A : {Alias{"PEPROCESS", "_KPROCESS", "_EPROCESS"},
                             Alias{"PETHREAD", "_KTHREAD", "_ETHREAD"}}) {
        if (Copy.Name != A.Name || Copy.Kind != TypeKind::Typedef ||
            !Copy.Target || Copy.Target->Kind != TypeExprKind::Pointer ||
            Copy.Target->Reference || !Copy.Target->Element ||
            Copy.Target->Element->Kind != TypeExprKind::Named ||
            Copy.Target->Element->NamedKind != TypeKind::Struct ||
            Copy.Target->Element->Name != A.Prefix)
          continue;
        const LocalType *Record = Library.find(A.Record);
        if (!Record || Record->Origin != TypeOrigin::PDB ||
            Record->Kind != TypeKind::Struct || !Record->Record ||
            !Record->Record->Defined || Record->Record->Members.empty())
          continue;
        const Member &Prefix = Record->Record->Members.front();
        if (Prefix.BitOffset != 0 || Prefix.BitWidth || !Prefix.Type ||
            Prefix.Type->Kind != TypeExprKind::Named ||
            Prefix.Type->NamedKind != TypeKind::Struct ||
            Prefix.Type->Name != A.Prefix)
          continue;
        auto Pointer = std::make_shared<TypeExpr>(*Copy.Target);
        auto Pointee = std::make_shared<TypeExpr>(*Pointer->Element);
        Pointee->Name = A.Record.str();
        Pointer->Element = std::move(Pointee);
        Copy.Target = std::move(Pointer);
      }
    }
    Library.define(std::move(Copy));
    // The write index never runs ahead of the current source type.
    Added[Merge.Types++] = Type;
  }
  if (Shared)
    Merge.Types = Headers.size();
  else
    Added.resize(Merge.Types);
  // A header record was laid out with the headers' types it holds by value;
  // one that holds a type the program sizes or aligns otherwise goes, as does
  // any type that names one gone.  A typedef has no layout of its own: it names
  // the program's type, as C binds it.
  for (bool Changed = !CopiesHeaderLayout; Changed;) {
    Changed = false;
    for (const LocalType *Source : Added) {
      const std::string &Name = Source->Name;
      if (Gone.contains(Name))
        continue;
      const LocalType *Type = Library.find(Name);
      const bool LaidOut = Type->Record && Type->Record->Defined;
      bool Incompatible = false;
      // A missing alias cannot be forward-declared, even through a pointer or
      // callback. A rejected record's tag remains available below.
      if (!Gone.empty())
        for (const std::string &Held : mentionedTypeNames(*Type))
          if (Gone.contains(Held)) {
            const LocalType *Missing = Headers.find(Held);
            if (Missing && (Missing->Kind == TypeKind::Typedef ||
                            Missing->Kind == TypeKind::Function))
              Incompatible = true;
          }
      for (const std::string &Held : valueDependencyNames(*Type))
        if (Gone.contains(Held) ||
            (LaidOut && !sameNamedLayout(Library, Headers, Held))) {
          Incompatible = true;
          break;
        }
      if (Incompatible) {
        Gone.insert(Name);
        Merge.Conflicts.push_back(Name);
        Changed = true;
      }
    }
  }
  // A record that goes stays declared: the types that point to it, which
  // need no layout of it, still name it.
  for (const std::string &Name : Merge.Conflicts) {
    const LocalType *Type = Library.find(Name);
    if (!Type)
      continue;
    --Merge.Types;
    if (Type->Record &&
        (Type->Kind == TypeKind::Struct || Type->Kind == TypeKind::Union)) {
      LocalType Declared = *Type;
      auto Record = std::make_shared<RecordDef>();
      Record->Union = Type->Record->Union;
      Record->Defined = false;
      Declared.Record = std::move(Record);
      Library.define(std::move(Declared));
      continue;
    }
    Library.remove(Name);
  }
  for (const auto &Entry : Headers.prototypes())
    if (!Library.findPrototype(Entry.first())) {
      // A primary typedef also owns the ordinary name. Struct/union/enum
      // tags without a typedef may still coexist with a function of the name.
      if (const LocalType *Type = Library.find(Entry.first());
          Type && hasOrdinaryTypeName(*Type))
        continue;
      LocalType Routine;
      Routine.Function = Entry.second;
      bool Compatible =
          allMentionedTypeNames(Routine, [&](llvm::StringRef Name) {
            return Library.find(Name) != nullptr;
          });
      const auto SameLayout = [&](const TypeExprRef &Type) {
        return CopiesHeaderLayout || !Type ||
               (Library.sizeOf(*Type) == Headers.sizeOf(*Type) &&
                Library.alignOf(*Type) == Headers.alignOf(*Type));
      };
      Compatible &= SameLayout(Entry.second->Return);
      for (const Parameter &Param : Entry.second->Params)
        Compatible &= SameLayout(Param.Type);
      if (!Compatible)
        continue;
      Library.definePrototype(Entry.first().str(), Entry.second);
      ++Merge.Prototypes;
    }
  return Merge;
}

} // namespace neverd::types

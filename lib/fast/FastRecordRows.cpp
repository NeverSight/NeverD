//===- FastRecordRows.cpp - Records header prototypes point to ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Finds the record a pointer of a header's prototype points to, through its
/// typedefs, and the one name the text calls it by.
///
//===----------------------------------------------------------------------===//

#include "FastRecordRows.h"

#include "neverd/libc/LibCFortify.h"
#include "neverd/libc/LibCStdioExt.h"
#include "neverd/types/Limits.h"
#include "neverd/types/LocalTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"

#include <cassert>
#include <map>
#include <optional>
#include <string_view>
#include <utility>

using namespace neverd;
using namespace neverd::fast;
using types::LocalType;
using types::TypeExpr;
using types::TypeExprKind;
using types::TypeKind;

namespace {

/// Whether programs name a type so: not as an implementation does its own.
bool isPublic(llvm::StringRef Name) {
  return !Name.starts_with("_") && !Name.ends_with("__");
}

/// The records any routine takes the address of a program's own kind of as:
/// a pointer to one says nothing of what lies there.
bool isGeneric(llvm::StringRef Name) { return Name == "sockaddr"; }

/// Whether an image of the kind \p Kind joins the library \p Of.
bool joins(types::HeaderImageKind Kind, types::HeaderLibrary Of) {
#define NEVERD_HEADER_LIBRARY_IMAGE(EachKind, Arch, Library)                   \
  if (Kind == types::HeaderImageKind::EachKind &&                              \
      Of == types::HeaderLibrary::Library)                                     \
    return true;
#include "neverd/types/HeaderLibraryImages.def"
  return false;
}

class RecordReader {
public:
  explicit RecordReader(const types::TypeLibrary &Library) : Library(Library) {}

  RecordRows read();
  /// Adds to \p Rows the routines of the C library \p Of that its headers
  /// leave out.
  void addUndeclared(types::HeaderLibrary Of, RecordRows &Rows) const;

private:
  /// What \p Type is through the typedefs that name it. \p Pointer is set to
  /// the last of them that names a pointer to a type directly.
  const TypeExpr *resolved(const TypeExpr *Type,
                           const LocalType **Pointer = nullptr) const {
    for (int Hops = 0; Type && Type->Kind == TypeExprKind::Named &&
                       Hops != ::neverd::limits::types::kMaxCTypeDefinitionHops;
         ++Hops) {
      const LocalType *Known = Library.find(Type->Name);
      if (!Known || Known->Kind != TypeKind::Typedef)
        return Type;
      Type = Known->Target.get();
      if (Pointer && Type && Type->Kind == TypeExprKind::Pointer)
        *Pointer = Known;
    }
    return Type;
  }
  /// The structure or union \p Type names, or null.
  const LocalType *recordOf(const TypeExpr *Type) const {
    const TypeExpr *Known = resolved(Type);
    if (!Known || Known->Kind != TypeExprKind::Named)
      return nullptr;
    const LocalType *Record = Library.find(Known->Name);
    return Record && (Record->Kind == TypeKind::Struct ||
                      Record->Kind == TypeKind::Union)
               ? Record
               : nullptr;
  }
  /// The record a value of \p Type points to, or null. \p Named has the names
  /// the prototype itself uses for the record and for the pointer.
  struct Names {
    llvm::StringRef Record, Pointer;
  };
  const LocalType *pointsTo(const TypeExpr *Type, Names &Named) const {
    const LocalType *Pointer = nullptr;
    const TypeExpr *Known = resolved(Type, &Pointer);
    if (!Known ||
        (Known->Kind != TypeExprKind::Pointer &&
         Known->Kind != TypeExprKind::Array) ||
        Known->Reference || !Known->Element)
      return nullptr;
    const LocalType *Record = recordOf(Known->Element.get());
    if (!Record || isGeneric(Record->Name))
      return nullptr;
    Named.Record = Known->Element->Name;
    if (Pointer)
      Named.Pointer = Pointer->Name;
    return Record;
  }
  ArgumentKind kindOf(const TypeExpr *Type) const;
  /// Whether a routine that returns \p Type may take the address its result
  /// goes to in front of its arguments: the type is a record, or another whose
  /// place each machine decides.
  bool returnsByValue(const TypeExpr *Type) const;
  RecordRows::Record named(const LocalType &Record) const;
  uint16_t number(const TypeExpr *Type, RecordRows &Rows);

  const types::TypeLibrary &Library;
  /// What the prototypes call each record and each pointer to it, with how
  /// often, by the record's name.
  struct Uses {
    std::map<std::string, unsigned> Records, Pointers;
  };
  llvm::StringMap<Uses> Used;
  /// Every typedef of each record.
  llvm::StringMap<std::vector<llvm::StringRef>> Typedefs;
  llvm::StringMap<uint16_t> Numbers;
};

} // namespace

ArgumentKind RecordReader::kindOf(const TypeExpr *Type) const {
  const TypeExpr *Known = resolved(Type);
  if (!Known)
    return ArgumentKind::Other;
  switch (Known->Kind) {
  case TypeExprKind::Pointer:
  case TypeExprKind::Array:
  case TypeExprKind::Function:
    return ArgumentKind::Pointer;
  case TypeExprKind::Builtin:
    switch (types::builtinInfo(Known->TheBuiltin).Class) {
    case types::BuiltinClass::Float: {
      // How a wider one is passed is each machine's own.
      const std::optional<uint64_t> Bytes = Library.sizeOf(*Known);
      return Bytes == 4   ? ArgumentKind::Float4
             : Bytes == 8 ? ArgumentKind::Float8
                          : ArgumentKind::Other;
    }
    case types::BuiltinClass::Void:
    case types::BuiltinClass::Complex:
      return ArgumentKind::Other;
    case types::BuiltinClass::Bool:
    case types::BuiltinClass::Character:
    case types::BuiltinClass::Integer:
      break;
    }
    break;
  case TypeExprKind::Enum:
    break;
  case TypeExprKind::Named:
    if (const LocalType *Named = Library.find(Known->Name);
        !Named || Named->Kind != TypeKind::Enum)
      return ArgumentKind::Other;
    break;
  case TypeExprKind::Record:
    return ArgumentKind::Other;
  }
  switch (Library.sizeOf(*Known).value_or(0)) {
  case 1:
    return ArgumentKind::Integer1;
  case 2:
    return ArgumentKind::Integer2;
  case 4:
    return ArgumentKind::Integer4;
  case 8:
    return ArgumentKind::Integer8;
  default:
    return ArgumentKind::Other;
  }
}

bool RecordReader::returnsByValue(const TypeExpr *Type) const {
  if (kindOf(Type) != ArgumentKind::Other)
    return false;
  const TypeExpr *Known = resolved(Type);
  return !Known || Known->Kind != TypeExprKind::Builtin ||
         types::builtinInfo(Known->TheBuiltin).Class !=
             types::BuiltinClass::Void;
}

RecordRows::Record RecordReader::named(const LocalType &Record) const {
  const uint64_t Bytes =
      Record.Record && Record.Record->Defined ? Record.Record->Size : 0;
  const auto Declared = [Bytes](llvm::StringRef Name) {
    return RecordRows::Record{Name.str() + " *", Bytes};
  };
  const auto Most = [](const std::map<std::string, unsigned> &Of) {
    llvm::StringRef Name;
    unsigned Times = 0;
    for (const auto &[Each, Count] : Of)
      if (isPublic(Each) && Count > Times) {
        Name = Each;
        Times = Count;
      }
    return Name;
  };
  if (Record.TypedefNamed && isPublic(Record.Name))
    return Declared(Record.Name);
  const auto Known = Used.find(Record.Name);
  assert(Known != Used.end() && "no prototype points to the record");
  if (const llvm::StringRef Name = Most(Known->second.Records); !Name.empty())
    return Declared(Name);
  const std::string Own =
      (Record.Kind == TypeKind::Union ? "union " : "struct ") + Record.Name;
  if (isPublic(Record.Name) && !Record.TypedefNamed)
    return Declared(Own);
  // A typedef no prototype uses: that of the record's own name before any
  // other, `UNICODE_STRING` of `struct _UNICODE_STRING`.
  const llvm::StringRef Bare = llvm::StringRef(Record.Name).trim('_');
  llvm::StringRef Name;
  if (const auto All = Typedefs.find(Record.Name); All != Typedefs.end())
    for (const llvm::StringRef Each : All->second)
      if (isPublic(Each) && (Name.empty() || (Each == Bare) > (Name == Bare) ||
                             ((Each == Bare) == (Name == Bare) && Each < Name)))
        Name = Each;
  if (!Name.empty())
    return Declared(Name);
  // One that programs only ever hold a pointer to is known by the pointer's
  // name, `HWND` and `locale_t`, and what the headers declare lies there
  // stands for something else.
  if (const llvm::StringRef Pointer = Most(Known->second.Pointers);
      !Pointer.empty())
    return {Pointer.str() + " ", 0};
  return Declared(Record.TypedefNamed ? Record.Name : Own);
}

uint16_t RecordReader::number(const TypeExpr *Type, RecordRows &Rows) {
  Names Named;
  const LocalType *Record = pointsTo(Type, Named);
  if (!Record)
    return 0;
  uint16_t &Number = Numbers[Record->Name];
  if (Number == 0) {
    Rows.Records.push_back(named(*Record));
    assert(Rows.Records.size() < UINT16_MAX && "too many records to number");
    Number = static_cast<uint16_t>(Rows.Records.size());
  }
  return Number;
}

RecordRows RecordReader::read() {
  std::vector<llvm::StringRef> Routines;
  for (const auto &Entry : Library.prototypes())
    Routines.push_back(Entry.getKey());
  llvm::sort(Routines);
  // What the prototypes call each record comes first: a record is named once.
  const auto Use = [&](const TypeExpr *Type) {
    Names Named;
    if (const LocalType *Record = pointsTo(Type, Named)) {
      Uses &Of = Used[Record->Name];
      if (Named.Record != Record->Name)
        ++Of.Records[Named.Record.str()];
      if (!Named.Pointer.empty())
        ++Of.Pointers[Named.Pointer.str()];
    }
  };
  for (const llvm::StringRef Name : Routines) {
    const types::FunctionDef &Function = *Library.findPrototype(Name);
    Use(Function.Return.get());
    for (const types::Parameter &Each : Function.Params)
      Use(Each.Type.get());
  }
  for (const LocalType *Type : Library.types())
    if (Type->Kind == TypeKind::Typedef)
      if (const LocalType *Record = recordOf(Type->Target.get()))
        if (Used.contains(Record->Name))
          Typedefs[Record->Name].push_back(Type->Name);
  RecordRows Rows;
  for (const llvm::StringRef Name : Routines) {
    const types::FunctionDef &Function = *Library.findPrototype(Name);
    RecordRows::Routine Routine;
    Routine.Name = Name.str();
    Routine.Result = number(Function.Return.get(), Rows);
    if (returnsByValue(Function.Return.get())) {
      // Nothing says which registers its arguments go in.
      Rows.Routines.push_back(std::move(Routine));
      continue;
    }
    Routine.Complete = !Function.Variadic;
    for (const types::Parameter &Each : Function.Params)
      Routine.Arguments.push_back(
          {kindOf(Each.Type.get()), number(Each.Type.get(), Rows)});
    Rows.Routines.push_back(std::move(Routine));
  }
  return Rows;
}

void RecordReader::addUndeclared(types::HeaderLibrary Of,
                                 RecordRows &Rows) const {
  const bool LongAddresses = types::pointerBytes(Library.dataModel()) == 8;
  // Each takes addresses, ints, and integers as wide as an address.
  const auto KindOf = [&](std::string_view Type) {
    return libc::isPointerType(Type)         ? ArgumentKind::Pointer
           : Type == "int" || !LongAddresses ? ArgumentKind::Integer4
                                             : ArgumentKind::Integer8;
  };
  const auto Add = [&](std::string_view Name, std::string_view Result,
                       llvm::ArrayRef<std::string_view> Parameters,
                       bool Variadic) {
    if (Library.findPrototype(llvm::StringRef(Name.data(), Name.size())))
      return;
    const auto Number = [&](std::string_view Type) -> uint16_t {
      for (const auto &[I, Each] : llvm::enumerate(Rows.Records))
        if (Each.Pointer == Type)
          return static_cast<uint16_t>(I + 1);
      return 0;
    };
    RecordRows::Routine Routine;
    Routine.Name = Name;
    Routine.Result = Number(Result);
    Routine.Complete = !Variadic;
    for (const std::string_view Type : Parameters)
      Routine.Arguments.push_back({KindOf(Type), Number(Type)});
    Rows.Routines.push_back(std::move(Routine));
  };
  // What glibc's headers have a program call in place of what it names.
  if (joins(types::HeaderImageKind::GNULinux, Of))
    for (const libc::LibCPrototype &Each : libc::kFortifyPrototypes)
      Add(Each.Name, Each.Return,
          llvm::ArrayRef(Each.Params.data(), Each.ParamCount), Each.Variadic);
  // The queries of <stdio_ext.h> take the stream first.
  if (joins(types::HeaderImageKind::GNULinux, Of) ||
      joins(types::HeaderImageKind::MuslLinux, Of) ||
      joins(types::HeaderImageKind::Android, Of))
    for (const std::string_view Name : libc::kStdioExtFunctions)
      Add(Name, {}, {"FILE *"}, /*Variadic=*/false);
}

RecordRows neverd::fast::recordRows(types::HeaderLibrary Of,
                                    const types::TypeLibrary &Headers) {
  RecordReader Reader(Headers);
  RecordRows Rows = Reader.read();
  Reader.addUndeclared(Of, Rows);
  return Rows;
}

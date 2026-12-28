//===- FastLibraryRecords.cpp - Records library routines name -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Looks a routine up in the table GenerateLibraryRecords.cpp makes when
/// NeverD is built. A build that cannot run a program of its own reads the
/// header libraries an image joins when it first meets such an image.
///
//===----------------------------------------------------------------------===//

#include "FastLibraryRecords.h"

#include "neverd/loader/HeaderImageKind.h"
#include "neverd/types/HeaderLibrary.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <type_traits>
#include <vector>

#ifndef NEVERD_FAST_LIBRARY_RECORDS
#include "llvm/ADT/StringMap.h"

#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#endif

using namespace neverd;
using namespace neverd::fast;

#ifdef NEVERD_FAST_LIBRARY_RECORDS

namespace {

/// A stretch of a text: a record's pointer or a routine's name.
struct TextRow {
  uint32_t Offset;
  uint32_t Length;
};

/// What the libraries \p Libraries has a bit for say a record takes.
struct SizeRow {
  uint16_t Record;
  uint32_t Libraries;
  uint32_t Bytes;
};

/// What the libraries \p Libraries has a bit for say of a routine.
struct RoutineRow {
  TextRow Name;
  uint32_t Libraries;
  uint32_t First;
  uint16_t Result;
  uint8_t Count;
  bool Complete;
};

#include "FastLibraryRecords.inc"

llvm::StringRef textOf(const unsigned char *Text, const TextRow &Row) {
  return llvm::StringRef(reinterpret_cast<const char *>(Text + Row.Offset),
                         Row.Length);
}

uint32_t bitOf(uint8_t Library) {
  return Library ? uint32_t(1) << (Library - 1) : 0;
}

} // namespace

llvm::StringRef neverd::fast::pointerTo(RecordName Of) {
  return textOf(PointerText, Pointers[static_cast<uint16_t>(Of) - 1]);
}

LibraryRecords::Routine LibraryRecords::find(llvm::StringRef Name) const {
  const auto Rows = std::equal_range(
      std::begin(Routines), std::end(Routines), Name,
      [](const auto &A, const auto &B) {
        const auto NameOf = [](const auto &Of) {
          if constexpr (std::is_same_v<std::decay_t<decltype(Of)>, RoutineRow>)
            return textOf(RoutineText, Of.Name);
          else
            return Of;
        };
        return NameOf(A) < NameOf(B);
      });
  for (const uint8_t Library : {First, Second})
    for (const RoutineRow &Row : llvm::make_range(Rows.first, Rows.second))
      if (Row.Libraries & bitOf(Library))
        return {static_cast<RecordName>(Row.Result), Row.Complete,
                llvm::ArrayRef(Arguments + Row.First, Row.Count)};
  return {};
}

RecordName LibraryRecords::named(llvm::StringRef Pointer) const {
  const auto *Row = llvm::lower_bound(
      Pointers, Pointer, [](const TextRow &Each, llvm::StringRef Asked) {
        return textOf(PointerText, Each) < Asked;
      });
  return Row != std::end(Pointers) && textOf(PointerText, *Row) == Pointer
             ? static_cast<RecordName>(Row - std::begin(Pointers) + 1)
             : RecordName::None;
}

bool LibraryRecords::holds(RecordName Of, uint64_t Bytes) const {
  const auto Record = static_cast<uint16_t>(Of);
  const SizeRow *Row =
      llvm::lower_bound(Sizes, Record, [](const SizeRow &Each, uint16_t Asked) {
        return Each.Record < Asked;
      });
  for (; Row != std::end(Sizes) && Row->Record == Record; ++Row)
    if (Row->Libraries & (bitOf(First) | bitOf(Second)))
      return Bytes <= Row->Bytes;
  return Bytes == 0;
}

#else

namespace {

/// What one header library says, with the numbers its records' names have.
struct Library {
  struct Routine {
    RecordName Result;
    bool Complete;
    std::vector<LibraryRecords::Argument> Arguments;
  };
  llvm::StringMap<Routine> Routines;
  std::map<RecordName, uint64_t> Bytes;
};

/// The header libraries read so far, and the names of their records.
struct Registry {
  std::mutex Lock;
  std::map<uint8_t, std::unique_ptr<const Library>> Libraries;
  std::deque<std::string> Pointers;
  llvm::StringMap<RecordName> Names;
};

Registry &registry() {
  static Registry Known;
  return Known;
}

RecordName numberOf(Registry &Known, llvm::StringRef Pointer) {
  const auto [Row, Added] = Known.Names.try_emplace(Pointer, RecordName::None);
  if (Added) {
    Known.Pointers.push_back(Pointer.str());
    Row->second = static_cast<RecordName>(Known.Pointers.size());
  }
  return Row->second;
}

const Library *libraryOf(uint8_t Number) {
  if (Number == 0)
    return nullptr;
  Registry &Known = registry();
  const std::lock_guard<std::mutex> Held(Known.Lock);
  std::unique_ptr<const Library> &Of = Known.Libraries[Number];
  if (!Of) {
    auto Made = std::make_unique<Library>();
    const auto Joined = static_cast<types::HeaderLibrary>(Number - 1);
    if (const types::TypeLibrary *Headers = types::headerLibrary(Joined)) {
      const RecordRows Rows = recordRows(Joined, *Headers);
      std::vector<RecordName> Records{RecordName::None};
      for (const RecordRows::Record &Each : Rows.Records) {
        Records.push_back(numberOf(Known, Each.Pointer));
        Made->Bytes[Records.back()] = Each.Bytes;
      }
      for (const RecordRows::Routine &Each : Rows.Routines) {
        Library::Routine &Routine = Made->Routines[Each.Name];
        Routine.Result = Records[Each.Result];
        Routine.Complete = Each.Complete;
        for (const RecordRows::Argument &Argument : Each.Arguments)
          Routine.Arguments.push_back(
              {Records[Argument.Record], Argument.Kind});
      }
    }
    Of = std::move(Made);
  }
  return Of.get();
}

} // namespace

llvm::StringRef neverd::fast::pointerTo(RecordName Of) {
  Registry &Known = registry();
  const std::lock_guard<std::mutex> Held(Known.Lock);
  return Known.Pointers[static_cast<uint16_t>(Of) - 1];
}

LibraryRecords::Routine LibraryRecords::find(llvm::StringRef Name) const {
  for (const uint8_t Number : {First, Second})
    if (const Library *Of = libraryOf(Number))
      if (const auto Row = Of->Routines.find(Name); Row != Of->Routines.end())
        return {Row->second.Result, Row->second.Complete,
                Row->second.Arguments};
  return {};
}

RecordName LibraryRecords::named(llvm::StringRef Pointer) const {
  // A name is known once the library it comes from was read.
  libraryOf(First);
  libraryOf(Second);
  Registry &Known = registry();
  const std::lock_guard<std::mutex> Held(Known.Lock);
  return Known.Names.lookup(Pointer);
}

bool LibraryRecords::holds(RecordName Of, uint64_t Bytes) const {
  for (const uint8_t Number : {First, Second})
    if (const Library *Known = libraryOf(Number))
      if (const auto Row = Known->Bytes.find(Of); Row != Known->Bytes.end())
        return Bytes <= Row->second;
  return Bytes == 0;
}

#endif

LibraryRecords::LibraryRecords(const BinaryImage &Image) {
  const std::optional<types::HeaderImageKind> Kind =
      headerImageKind(Image, Image.DynInfo.PESubsystem);
  if (!Kind)
    return;
  uint8_t *Next[] = {&First, &Second};
  for (const auto &[At, Library] :
       llvm::enumerate(types::imageHeaderLibraries(*Kind, Image.Arch)))
    if (At < std::size(Next))
      *Next[At] = static_cast<uint8_t>(static_cast<unsigned>(Library) + 1);
}

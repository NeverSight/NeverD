//===- GenerateLibraryRecords.cpp - Index records of header routines ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads every header library embedded in this build and writes the table of
/// FastLibraryRecords.cpp: the records' names, what each library says one
/// takes, and by routine which of its parameters and results are pointers to
/// them. Libraries that say the same of a routine or a record share the row.
///
//===----------------------------------------------------------------------===//

#include "FastRecordRows.h"

#include "neverd/types/HeaderLibrary.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

constexpr unsigned LibraryCount = 0
#define NEVERD_HEADER_LIBRARY(Id, Name, File, Model, ABI, Spelling) +1
#include "neverd/types/HeaderLibraries.def"
    ;
static_assert(LibraryCount <= 32, "a row has a bit for each library");

/// A routine as some libraries declare it: its result's record, whether its
/// parameters are all it is passed, and their records, each with its kind.
using List = std::vector<std::pair<uint16_t, fast::ArgumentKind>>;
using Declared = std::tuple<uint16_t, bool, List>;

const char *kindName(fast::ArgumentKind Kind) {
  switch (Kind) {
  case fast::ArgumentKind::Other:
    return "Other";
  case fast::ArgumentKind::Integer1:
    return "Integer1";
  case fast::ArgumentKind::Integer2:
    return "Integer2";
  case fast::ArgumentKind::Integer4:
    return "Integer4";
  case fast::ArgumentKind::Integer8:
    return "Integer8";
  case fast::ArgumentKind::Pointer:
    return "Pointer";
  case fast::ArgumentKind::Float4:
    return "Float4";
  case fast::ArgumentKind::Float8:
    return "Float8";
  }
  return "Other";
}

/// Texts one after the other, with where each starts.
class TextTable {
public:
  std::pair<size_t, size_t> add(llvm::StringRef Text) {
    const std::pair<size_t, size_t> At(Bytes.size(), Text.size());
    Bytes += Text;
    return At;
  }
  void write(llvm::raw_ostream &OS, llvm::StringRef Name) const {
    // A byte array needs no per-name relocation or C++ string escaping.
    OS << "static constexpr unsigned char " << Name << "[] = {";
    for (const auto &[I, Byte] : llvm::enumerate(Bytes))
      OS << (I % 24 ? "" : "\n  ")
         << static_cast<unsigned>(static_cast<unsigned char>(Byte)) << ',';
    OS << "\n};\n";
  }

private:
  std::string Bytes;
};

bool emit(llvm::raw_ostream &OS) {
  std::vector<fast::RecordRows> Libraries;
  std::set<std::string> Names;
  std::set<std::string> Routines;
  for (unsigned L = 0; L != LibraryCount; ++L) {
    std::string Error;
    const auto Of = static_cast<types::HeaderLibrary>(L);
    const auto *Headers = types::headerLibrary(Of, &Error);
    if (!Headers) {
      llvm::errs() << Error << '\n';
      return false;
    }
    Libraries.push_back(fast::recordRows(Of, *Headers));
    const fast::RecordRows &Rows = Libraries.back();
    for (const fast::RecordRows::Record &Each : Rows.Records)
      Names.insert(Each.Pointer);
    for (const fast::RecordRows::Routine &Each : Rows.Routines)
      if (Each.Result || Each.Complete ||
          llvm::any_of(Each.Arguments, [](const auto &Argument) {
            return Argument.Record != 0;
          }))
        Routines.insert(Each.Name);
  }
  if (Names.empty() || Routines.empty()) {
    llvm::errs() << "No records in the header libraries\n";
    return false;
  }
  std::map<std::string, uint16_t> Numbers;
  TextTable PointerText;
  std::vector<std::pair<size_t, size_t>> Pointers;
  for (const std::string &Name : Names) {
    Pointers.push_back(PointerText.add(Name));
    Numbers.try_emplace(Name, static_cast<uint16_t>(Pointers.size()));
  }
  // By record and size, and by routine and what is said of it, the libraries
  // that say so. A library that declares a routine another one names a record
  // of says so too where it names none: the first to declare one gives it.
  std::map<std::pair<uint16_t, uint64_t>, uint32_t> Sizes;
  std::map<std::string, std::map<Declared, uint32_t>> Rows;
  for (const auto &[L, Library] : llvm::enumerate(Libraries)) {
    const uint32_t Bit = uint32_t(1) << L;
    const auto NumberOf = [&, &Library = Library](uint16_t Record) -> uint16_t {
      return Record ? Numbers.at(Library.Records[Record - 1].Pointer) : 0;
    };
    for (const fast::RecordRows::Record &Each : Library.Records)
      Sizes[{Numbers.at(Each.Pointer), Each.Bytes}] |= Bit;
    for (const fast::RecordRows::Routine &Each : Library.Routines) {
      if (!Routines.count(Each.Name))
        continue;
      List Takes;
      for (const fast::RecordRows::Argument &Argument : Each.Arguments)
        Takes.emplace_back(NumberOf(Argument.Record), Argument.Kind);
      if (Takes.size() > UINT8_MAX) {
        llvm::errs() << Each.Name << " takes too many arguments to count\n";
        return false;
      }
      Rows[Each.Name]
          [{NumberOf(Each.Result), Each.Complete, std::move(Takes)}] |= Bit;
    }
  }
  PointerText.write(OS, "PointerText");
  OS << "static constexpr TextRow Pointers[] = {\n";
  for (const auto &[Offset, Length] : Pointers)
    OS << "  {" << Offset << ", " << Length << "},\n";
  OS << "};\nstatic constexpr SizeRow Sizes[] = {\n";
  for (const auto &[Of, Said] : Sizes)
    OS << "  {" << Of.first << ", " << Said << "u, " << Of.second << "},\n";
  OS << "};\n";
  TextTable RoutineText;
  std::string RoutineRows;
  llvm::raw_string_ostream RowsOS(RoutineRows);
  // Routines that take the same share the list.
  std::map<List, size_t> Lists;
  std::vector<const List *> InOrder;
  size_t Arguments = 0;
  for (const auto &[Name, Each] : Rows) {
    const auto [Offset, Length] = RoutineText.add(Name);
    for (const auto &[Says, Said] : Each) {
      const auto &[Result, Complete, Takes] = Says;
      const auto [Known, Added] = Lists.try_emplace(Takes, Arguments);
      if (Added) {
        InOrder.push_back(&Known->first);
        Arguments += Takes.size();
      }
      RowsOS << "  {{" << Offset << ", " << Length << "}, " << Said << "u, "
             << Known->second << ", " << Result << ", " << Takes.size() << ", "
             << (Complete ? "true" : "false") << "},\n";
    }
  }
  OS << "static constexpr LibraryRecords::Argument Arguments[] = {\n";
  for (const List *Takes : InOrder)
    for (const auto &[Record, Kind] : *Takes)
      OS << "  {RecordName(" << Record << "), ArgumentKind::" << kindName(Kind)
         << "},\n";
  OS << "};\n";
  RoutineText.write(OS, "RoutineText");
  OS << "static constexpr RoutineRow Routines[] = {\n" << RoutineRows << "};\n";
  return true;
}

} // namespace

int main(int Argc, char **Argv) {
  if (Argc != 2) {
    llvm::errs() << "Usage: NeverDFastRecordGenerator <output>\n";
    return 1;
  }
  std::error_code Error;
  llvm::raw_fd_ostream OS(Argv[1], Error);
  if (Error) {
    llvm::errs() << Argv[1] << ": " << Error.message() << '\n';
    return 1;
  }
  OS << "// Generated by GenerateLibraryRecords.cpp. Do not edit.\n";
  if (!emit(OS))
    return 1;
  OS.close();
  if (OS.has_error()) {
    llvm::errs() << Argv[1] << ": " << OS.error().message() << '\n';
    OS.clear_error();
    return 1;
  }
  return 0;
}

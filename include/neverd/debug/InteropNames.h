//===- InteropNames.h - Names other tools write as text --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The names, comments and functions other tools write as text about a
/// program, read as records: an IDC script (IDA's dump of a database: its
/// set_name, set_cmt, add_func, set_func_flags and apply_type calls and the
/// older names of each), a symbol list as nm writes it (address, kind,
/// name), a CSV table of addresses and names, and Ghidra's XML export of a
/// program (its symbols, functions and comments). No record states which
/// input it describes: the reader of the records judges that by where they
/// lie.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_INTEROPNAMES_H
#define NEVERD_DEBUG_INTEROPNAMES_H

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::interop {

enum class Format { IDC, Nm, CSV, GhidraXML };

/// The format's name, as an import option names it: idc, nm, csv or
/// ghidra-xml.
llvm::StringRef formatName(Format F);
std::optional<Format> formatNamed(llvm::StringRef Name);

struct Name {
  uint64_t Address = 0;
  std::string Text;
};

struct Comment {
  uint64_t Address = 0;
  std::string Text;
  bool Repeatable = false;
};

struct Function {
  uint64_t Start = 0;
  std::optional<uint64_t> End;
  /// Its C declaration, where the text states one.
  std::string Declaration;
  std::optional<bool> NoReturn;
};

struct Records {
  std::vector<Name> Names;
  std::vector<Comment> Comments;
  std::vector<Function> Functions;
};

/// The format of \p Text, named \p FileName: by its contents, and its
/// extension where they leave it open. An error where neither tells.
llvm::Expected<Format> detectFormat(llvm::StringRef FileName,
                                    llvm::StringRef Text);

/// The records \p Text states in format \p F, at most \p MaxRecords; an
/// error for text that is not of the format or states more records.
llvm::Expected<Records> read(Format F, llvm::StringRef Text, size_t MaxRecords);

/// The formats records are written in: those read above, and an IDAPython
/// script, a Ghidra script in Java and a linker map as IDA and MSVC write
/// it, segment:offset publics after a table of the segments.
enum class OutputFormat { IDC, IDAPython, GhidraXML, GhidraJava, Map, Nm, CSV };

/// The format's name, as an export option names it: idc, idapython,
/// ghidra-xml, ghidra-java, map, nm or csv.
llvm::StringRef outputFormatName(OutputFormat F);
std::optional<OutputFormat> outputFormatNamed(llvm::StringRef Name);

/// What a writer needs to know of the program the records describe.
struct Program {
  /// Its file's name, as the scripts and XML name it.
  std::string Name;
  /// The bytes of an address: 4 or 8.
  unsigned AddressBytes = 8;
  /// Where NeverD read the image: the IDAPython and Java scripts place each
  /// address as far from where their tool loads it, as Ghidra loads a shared
  /// object of base 0 at 0x100000.
  uint64_t ImageBase = 0;
  struct Section {
    std::string Name;
    uint64_t Start = 0, Size = 0;
    bool Code = false;
  };
  /// Its sections in their order: a map numbers its segments by them.
  std::vector<Section> Sections;
  /// A map gives each public's offset from its section, as link.exe and IDA
  /// do for a PE image; else the address itself, as IDA does for a flat one.
  bool SectionOffsets = false;
};

struct Written {
  std::string Text;
  /// Records the format cannot state: a comment in nm or a map, a name a map
  /// places in no section.
  size_t Dropped = 0;
};

/// \p R in format \p F, functions first, then names, then comments, each by
/// address. A name the format cannot spell (a CSV field quotes it; an IDC
/// or a script escapes it) is still written; what the format has no place
/// for is counted as dropped.
Written write(OutputFormat F, const Records &R, const Program &P);

} // namespace neverd::interop

#endif // NEVERD_DEBUG_INTEROPNAMES_H

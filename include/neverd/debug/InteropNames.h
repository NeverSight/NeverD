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

} // namespace neverd::interop

#endif // NEVERD_DEBUG_INTEROPNAMES_H

//===- SupportNote.h - The note naming C support files ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The `neverd.support` note that C calling into NeverD's C support library
/// begins with: how the SDK starts it, and the files it names, as the CLI's
/// --support-dir and the workbench's source export read them back to write
/// those files (neverd_c_support_file) beside the C.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_SUPPORTNOTE_H
#define NEVERD_SDK_SUPPORTNOTE_H

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::sdk {

/// How the note begins: the file names follow, each after a space, then the
/// note's explanation in parentheses and the comment's end.
inline constexpr std::string_view SupportNoteMarker = "/* neverd.support:";

/// The files the note of \p Text names, in its order: the words after the
/// marker, up to the explanation or the comment's end. None when \p Text
/// carries no note.
inline std::vector<std::string> supportNoteFiles(std::string_view Text) {
  std::vector<std::string> Files;
  const size_t At = Text.find(SupportNoteMarker);
  if (At == std::string_view::npos)
    return Files;
  std::string_view Names = Text.substr(At + SupportNoteMarker.size());
  Names = Names.substr(0, std::min(Names.find('('), Names.find("*/")));
  const auto Space = [](char C) {
    return C == ' ' || C == '\t' || C == '\n' || C == '\r';
  };
  size_t Begin = 0;
  while (Begin < Names.size()) {
    while (Begin < Names.size() && Space(Names[Begin]))
      ++Begin;
    size_t End = Begin;
    while (End < Names.size() && !Space(Names[End]))
      ++End;
    if (End > Begin)
      Files.emplace_back(Names.substr(Begin, End - Begin));
    Begin = End;
  }
  return Files;
}

} // namespace neverd::sdk

#endif // NEVERD_SDK_SUPPORTNOTE_H

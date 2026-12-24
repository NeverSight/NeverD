//===- ImportedNames.h - Names and comments another tool gives -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// How the names and comments another tool states about the loaded image
/// become the user's: each name as neverd_rename_addr gives one, refused
/// with its reason where neverd_name_check refuses it, where the image maps
/// nothing or where the tool made it up from the address; each address's
/// comments as its annotation. An IDA database's import and the import of
/// the text other tools write share them.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_IMPORTEDNAMES_H
#define NEVERD_SDK_CAPI_IMPORTEDNAMES_H

#include "SessionImpl.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/JSON.h"

#include <cstdint>
#include <map>
#include <string>
#include <utility>

namespace neverd::sdk {

struct ImportedNamesResult {
  size_t Applied = 0, Unchanged = 0;
  /// {"address","name","reason"}, at most the cap the caller gives.
  llvm::json::Array Refused;
};

/// Gives the image the names \p Names, (address, name) pairs, as the user's,
/// unless \p DryRun; with \p Persist each is saved as neverd_rename_addr
/// saves it. Lists at most \p MaxRefusals refused names.
ImportedNamesResult
applyImportedNames(Session &S, neverd_session_t Sess,
                   llvm::ArrayRef<std::pair<uint64_t, std::string>> Names,
                   bool DryRun, bool Persist, size_t MaxRefusals);

/// Gives each address of \p Texts its text as its annotation, unless
/// \p DryRun, where the image maps it and its annotation differs; with
/// \p Persist the annotations are saved. The count of annotations given, or
/// the error of saving them.
llvm::Expected<size_t>
applyImportedComments(Session &S, neverd_session_t Sess,
                      std::map<uint64_t, std::string> Texts, bool DryRun,
                      bool Persist);

} // namespace neverd::sdk

#endif // NEVERD_SDK_CAPI_IMPORTEDNAMES_H

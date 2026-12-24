//===- ImportedNames.cpp - Names and comments another tool gives ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ImportedNames.h"

#include "JSONText.h"

#include "neverd/debug/MapDebugContextBase.h"
#include "neverd/sdk/NeverDCAPIPersist.h"

namespace neverd::sdk {

ImportedNamesResult
applyImportedNames(Session &S, neverd_session_t Sess,
                   llvm::ArrayRef<std::pair<uint64_t, std::string>> Names,
                   bool DryRun, bool Persist, size_t MaxRefusals) {
  ImportedNamesResult Result;
  for (const auto &[Address, Name] : Names) {
    const auto Refuse = [&](llvm::StringRef Why) {
      if (Result.Refused.size() < MaxRefusals)
        Result.Refused.push_back(
            llvm::json::Object{{"address", vaHex(Address)},
                               {"name", jsonSafeText(Name)},
                               {"reason", Why.str()}});
    };
    if (!S.Img.getSegmentFor(Address)) {
      Refuse("the image maps nothing there");
      continue;
    }
    if (isAutomaticNameOf(Name, Address)) {
      Refuse("a name made up from its address");
      continue;
    }
    if (neverd_name_check(Sess, Address, Name.c_str()) != 0) {
      Refuse(neverd_last_error(Sess));
      continue;
    }
    if (const auto Present = S.Renames.find(Address);
        Present != S.Renames.end() && Present->second == Name) {
      ++Result.Unchanged;
      continue;
    }
    if (!DryRun && renameAddress(S, Sess, Address, Name, Persist) != 0) {
      Refuse(neverd_last_error(Sess));
      continue;
    }
    ++Result.Applied;
  }
  return Result;
}

llvm::Expected<size_t>
applyImportedComments(Session &S, neverd_session_t Sess,
                      std::map<uint64_t, std::string> Texts, bool DryRun,
                      bool Persist) {
  for (auto It = Texts.begin(); It != Texts.end();) {
    const auto Present = S.Annotations.find(It->first);
    if (!S.Img.getSegmentFor(It->first) || It->second.empty() ||
        (Present != S.Annotations.end() && Present->second == It->second))
      It = Texts.erase(It);
    else
      ++It;
  }
  if (!DryRun) {
    for (const auto &[Address, Text] : Texts)
      neverd_annotation_set(Sess, Address, Text.c_str());
    if (Persist && !Texts.empty() && neverd_annotations_save(Sess) != 0)
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     neverd_last_error(Sess));
  }
  return Texts.size();
}

} // namespace neverd::sdk

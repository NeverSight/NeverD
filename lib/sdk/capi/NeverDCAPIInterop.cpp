//===- NeverDCAPIInterop.cpp - Names other tools write as text --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The names, comments and functions an IDC script, an nm symbol list, a
/// CSV table or Ghidra's XML export states about the loaded image, given to
/// it as the user's.
//===----------------------------------------------------------------------===//

#include "ImportedNames.h"
#include "JSONText.h"
#include "SessionImpl.h"

#include "neverd/debug/InteropNames.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDCAPIPersist.h"

#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"

#include <map>
#include <set>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

const char *neverd_interop_import_json(neverd_session_t Sess, const char *Path,
                                       const char *OptionsJSON) {
  auto *S = toSession(Sess);
  S->clearError();
  const auto Fail = [&](const llvm::Twine &Why) -> const char * {
    S->setError(Why.str());
    return nullptr;
  };
  if (!S->Loaded)
    return Fail("no binary loaded");
  if (!Path)
    return Fail("no file to import");
  auto Parsed = llvm::json::parse(OptionsJSON ? OptionsJSON : "{}");
  if (!Parsed) {
    llvm::consumeError(Parsed.takeError());
    return Fail("invalid options JSON");
  }
  const auto *Options = Parsed->getAsObject();
  if (!Options)
    return Fail("options must be an object");
  for (const auto &Field : *Options)
    if (Field.first != "format" && Field.first != "names" &&
        Field.first != "comments" && Field.first != "functions" &&
        Field.first != "dry_run" && Field.first != "persist")
      return Fail("unknown option " + Field.first.str());
  for (const llvm::StringRef Key :
       {"names", "comments", "functions", "dry_run", "persist"})
    if (Options->get(Key) && !Options->getBoolean(Key))
      return Fail(Key + " must be a boolean");
  if (Options->get("format") && !Options->getString("format"))
    return Fail("format must be a string");
  const llvm::StringRef FormatOption =
      Options->getString("format").value_or("auto");
  const bool WantNames = Options->getBoolean("names").value_or(true);
  const bool WantComments = Options->getBoolean("comments").value_or(true);
  const bool WantFunctions = Options->getBoolean("functions").value_or(true);
  const bool DryRun = Options->getBoolean("dry_run").value_or(false);
  const bool Persist = Options->getBoolean("persist").value_or(true);

  auto File = llvm::MemoryBuffer::getFile(Path, /*IsText=*/false,
                                          /*RequiresNullTerminator=*/false);
  if (!File)
    return Fail(llvm::Twine("cannot read ") + Path + ": " +
                File.getError().message());
  const llvm::StringRef Text = (*File)->getBuffer();
  if (Text.size() > kMaxInteropFileBytes)
    return Fail("the file is larger than an import reads");
  interop::Format Format;
  if (FormatOption == "auto") {
    auto Detected = interop::detectFormat(Path, Text);
    if (!Detected)
      return Fail(llvm::toString(Detected.takeError()));
    Format = *Detected;
  } else if (const auto Named = interop::formatNamed(FormatOption)) {
    Format = *Named;
  } else {
    return Fail("format must be auto, idc, nm, csv or ghidra-xml");
  }
  auto Records = interop::read(Format, Text, kMaxInteropRecords);
  if (!Records)
    return Fail(llvm::toString(Records.takeError()));

  // No record names the build it describes: where its addresses lie
  // judges that. Most of them where the image maps nothing means another
  // build, or one rebased to another address.
  size_t Stated = 0, Mapped = 0;
  const auto Count = [&](uint64_t Address) {
    ++Stated;
    Mapped += S->Img.getSegmentFor(Address) != nullptr;
  };
  for (const auto &N : Records->Names)
    Count(N.Address);
  for (const auto &F : Records->Functions)
    Count(F.Start);
  for (const auto &C : Records->Comments)
    Count(C.Address);
  if (Stated && Mapped * 2 < Stated)
    return Fail("most of the file's addresses lie where the image maps "
                "nothing: it describes another build, or one rebased to "
                "another address");

  // Functions first, so that names and declarations find them.
  size_t Created = 0, Statements = 0;
  llvm::json::Array FunctionRefusals;
  if (WantFunctions) {
    std::map<uint64_t, const interop::Function *> ByStart;
    for (const auto &F : Records->Functions)
      ByStart[F.Start] = &F;
    for (const auto &[Start, F] : ByStart) {
      const auto Refuse = [&](llvm::StringRef Why) {
        if (FunctionRefusals.size() < kMaxInteropImportRefusals)
          FunctionRefusals.push_back(llvm::json::Object{
              {"address", vaHex(Start)}, {"reason", Why.str()}});
      };
      if (!S->Img.getSegmentFor(Start) || !S->Img.isCodeAddress(Start)) {
        Refuse("the image maps no code there");
        continue;
      }
      if (!S->functionIndexAt(Start)) {
        if (!DryRun && neverd_func_create(Sess, Start) != 0) {
          Refuse(neverd_last_error(Sess));
          continue;
        }
        ++Created;
      }
      llvm::json::Object Row;
      if (!F->Declaration.empty())
        Row["type"] = F->Declaration;
      if (F->NoReturn)
        Row["noreturn"] = *F->NoReturn;
      if (Row.empty())
        continue;
      if (!DryRun) {
        const std::string Edit = jsonToString(std::move(Row));
        if (neverd_func_edit(Sess, Start, Edit.c_str()) != 0) {
          Refuse(neverd_last_error(Sess));
          continue;
        }
      }
      ++Statements;
    }
    if (!DryRun && Persist && (Created || Statements) &&
        neverd_functions_save(Sess) != 0)
      return Fail(neverd_last_error(Sess));
  }

  ImportedNamesResult Named;
  if (WantNames) {
    // The last name a file gives an address is its name.
    std::map<uint64_t, std::string> Last;
    for (const auto &N : Records->Names)
      Last[N.Address] = N.Text;
    std::vector<std::pair<uint64_t, std::string>> Given(Last.begin(),
                                                        Last.end());
    Named = applyImportedNames(*S, Sess, Given, DryRun, Persist,
                               kMaxInteropImportRefusals);
  }

  size_t Commented = 0;
  if (WantComments) {
    // One annotation an address: its regular comments, then its repeatable
    // ones, as IDA shows them.
    std::map<uint64_t, std::string> Texts;
    for (const bool Repeatable : {false, true})
      for (const auto &C : Records->Comments) {
        if (C.Repeatable != Repeatable || C.Text.empty())
          continue;
        auto &Text = Texts[C.Address];
        if (!Text.empty())
          Text += "\n";
        Text += C.Text;
      }
    auto Annotated =
        applyImportedComments(*S, Sess, std::move(Texts), DryRun, Persist);
    if (!Annotated)
      return Fail(llvm::toString(Annotated.takeError()));
    Commented = *Annotated;
  }
  S->clearError();
  return dupStr(jsonToString(llvm::json::Object{
      {"format", interop::formatName(Format)},
      {"names",
       llvm::json::Object{{"applied", static_cast<int64_t>(Named.Applied)},
                          {"unchanged", static_cast<int64_t>(Named.Unchanged)},
                          {"refused", std::move(Named.Refused)}}},
      {"comments",
       llvm::json::Object{{"applied", static_cast<int64_t>(Commented)}}},
      {"functions",
       llvm::json::Object{{"created", static_cast<int64_t>(Created)},
                          {"stated", static_cast<int64_t>(Statements)},
                          {"refused", std::move(FunctionRefusals)}}},
      {"dry_run", DryRun},
      {"persist", Persist}}));
}

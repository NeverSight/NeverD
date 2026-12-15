//===- NeverDCAPICxxClasses.cpp - C++ classes as JSON --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The classes an image's C++ run-time type information describes, with
/// their bases and virtual tables, for neverd_cxx_classes_json.
//===----------------------------------------------------------------------===//

#include "InstructionFlow.h"
#include "JSONText.h"
#include "SessionImpl.h"

#include "neverd/loader/Cxx/CxxClasses.h"
#include "neverd/sdk/NeverDCAPIQuery.h"

#include "llvm/Support/JSON.h"

#include <optional>
#include <set>
#include <vector>

using namespace neverd;
using namespace neverd::sdk;

const char *neverd_cxx_classes_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  S->synchronizeFunctions();
  // What the code of analyzed functions refers to: an address within a
  // virtual table's slots starts another object, such as an array of
  // function pointers placed right after the table.
  std::set<va_t> Referenced;
  if (S->PipeRan && S->PipeResult.Success)
    for (std::optional<va_t> Next = 0; Next;) {
      const FunctionPage Page =
          functionPage(*S, *Next, FunctionPage::MaxFunctionsPerPage);
      std::vector<std::vector<va_t>> Found(Page.Functions.size());
      if (!decodeFunctionReferences(
              *S, Page,
              [&](size_t Index, va_t, llvm::StringRef,
                  const InstructionFlow &Flow, unsigned, InstructionMode) {
                for (const InstructionRef &Ref : Flow.Refs)
                  Found[Index].push_back(Ref.To);
              },
              nullptr, /*IncludeInstructionText=*/false))
        break;
      for (const auto &Each : Found)
        Referenced.insert(Each.begin(), Each.end());
      Next = Page.NextEntry;
    }
  llvm::json::Array Rows;
  for (const CxxClass &Class : recoverCxxClasses(S->Img, &Referenced)) {
    llvm::json::Array Bases;
    for (const CxxBaseClass &Base : Class.Bases) {
      llvm::json::Object Row{{"name", jsonSafeText(Base.Name)},
                             {"offset", Base.Offset},
                             {"virtual", Base.Virtual},
                             {"public", Base.Public}};
      if (Base.TypeInfo)
        Row["typeinfo"] = vaHex(Base.TypeInfo);
      Bases.push_back(std::move(Row));
    }
    llvm::json::Array Tables;
    for (const CxxVirtualTable &Table : Class.VirtualTables) {
      llvm::json::Array Slots;
      for (const CxxVirtualSlot &Slot : Table.Slots) {
        llvm::json::Object Row;
        if (Slot.Function) {
          Row["function"] = vaHex(Slot.Function);
          // The name the function list shows, where it lists the function.
          const llvm::json::Object Identity =
              S->functionIdentity(Slot.Function);
          if (const auto Name = Identity.getString("display_name"))
            Row["name"] = Name->str();
        }
        if (!Slot.Symbol.empty())
          Row["symbol"] = jsonSafeText(Slot.Symbol);
        Slots.push_back(std::move(Row));
      }
      Tables.push_back(llvm::json::Object{{"address", vaHex(Table.Address)},
                                          {"offset", Table.Offset},
                                          {"slots", std::move(Slots)}});
    }
    Rows.push_back(llvm::json::Object{
        {"name", jsonSafeText(Class.Name)},
        {"mangled_name", jsonSafeText(Class.MangledName)},
        {"abi", Class.ABI == CxxRTTIABI::Itanium ? "itanium" : "microsoft"},
        {"typeinfo", vaHex(Class.TypeInfo)},
        {"bases", std::move(Bases)},
        {"vtables", std::move(Tables)}});
  }
  return dupStr(jsonToString(llvm::json::Object{{"classes", std::move(Rows)}}));
}

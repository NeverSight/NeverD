//===- ParameterPacks.cpp - Names of a pack's parameters ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/debug/ParameterPacks.h"

#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSet.h"

using namespace neverd;

void neverd::namePackParameters(
    std::vector<std::pair<std::string, TypeRef>> &Params) {
  /// How many parameters have each name, then how many of them are named.
  llvm::StringMap<unsigned> Uses;
  bool Packs = false;
  for (const auto &Param : Params) {
    const llvm::StringRef Name = Param.first;
    Packs |= Name.starts_with("<") && Name.ends_with(">");
    if (!Name.empty())
      Packs |= ++Uses[Name] > 1;
  }
  if (!Packs)
    return;
  llvm::StringSet<> Taken;
  for (const auto &Use : Uses)
    if (Use.second == 1)
      Taken.insert(Use.first());
  llvm::StringMap<unsigned> Numbers;
  for (auto &Param : Params) {
    llvm::StringRef Name = Param.first;
    std::string Own;
    if (Name.size() > 2 && Name.starts_with("<") && Name.ends_with(">"))
      Own = Name.drop_front().drop_back().str();
    else if (!Name.empty() && Uses.lookup(Name) > 1)
      Own = (Name + "_").str() + std::to_string(Numbers[Name]++);
    else
      continue;
    Param.first = Taken.insert(Own).second ? std::move(Own) : std::string();
  }
}

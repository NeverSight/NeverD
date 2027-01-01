//===- LinuxModuleDependencies.cpp - Module prerequisites ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// scripts/mod/modpost.c writes a comma-separated list of module basenames
/// for providers outside vmlinux. A missing record is not an empty list.
//===----------------------------------------------------------------------===//

#include "LinuxModuleDependencies.h"

#include "LinuxKernelImage.h"

#include "neverd/modules/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <map>

namespace neverd::emulation::linux_supervisor {
namespace {
llvm::Expected<std::string> moduleName(llvm::StringRef Name) {
  if (Name.empty() || Name.size() > modules::input_limit::IDBytes ||
      !llvm::all_of(Name, [](char C) {
        return llvm::isAlnum(C) || C == '_' || C == '-';
      }))
    return failure("missing or invalid module name in .modinfo");
  std::string Normalized = Name.str();
  std::replace(Normalized.begin(), Normalized.end(), '-', '_');
  return Normalized;
}
} // namespace

llvm::Expected<std::vector<std::string>>
moduleDependencyOrder(const LinuxModuleInfo &Primary, ModuleInfoLookup Lookup) {
  auto Root = moduleName(Primary.Name);
  if (!Root)
    return Root.takeError();
  std::vector<std::string> Ordered;
  enum class Status { Visiting, Ready };
  std::map<std::string, Status> Seen{{*Root, Status::Visiting}};
  auto Visit = [&](auto &&Self, const LinuxModuleInfo &Info) -> llvm::Error {
    if (!Info.Dependencies)
      return failure("missing or ambiguous .modinfo depends for " + Info.Name);
    auto Names = *Info.Dependencies;
    if (Names.ends_with(","))
      return failure("empty dependency in .modinfo for " + Info.Name);
    while (!Names.empty()) {
      const auto [Head, Rest] = Names.split(',');
      Names = Rest;
      auto ID = moduleName(Head);
      if (!ID)
        return ID.takeError();
      auto [It, Added] = Seen.try_emplace(*ID, Status::Visiting);
      if (!Added) {
        if (It->second == Status::Visiting)
          return failure("cyclic module dependency on " + *ID);
        continue;
      }
      // The primary is counted in Seen. Bound depth and breadth before IO.
      if (Seen.size() - 1 > limits::emulation::kLinuxKernelMaxDependencies)
        return failure("too many module dependencies");
      auto Dep = Lookup(*ID);
      if (!Dep)
        return Dep.takeError();
      auto Actual = moduleName(Dep->Name);
      if (!Actual)
        return Actual.takeError();
      if (*Actual != *ID)
        return failure("module ID " + *ID + " disagrees with .modinfo name " +
                       *Actual);
      if (auto E = Self(Self, *Dep))
        return E;
      It->second = Status::Ready;
      Ordered.push_back(std::move(*ID));
    }
    return llvm::Error::success();
  };
  if (auto E = Visit(Visit, Primary))
    return std::move(E);
  return Ordered;
}
} // namespace neverd::emulation::linux_supervisor

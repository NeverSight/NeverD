#include "ObjCReceiverDeclarations.h"

#include "../MachO/DarwinRuntimeImport.h"

#include "neverd/ir/SourceABI.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ObjC/ObjCEncoding.h"

#include <cstdint>
#include <map>
#include <tuple>

namespace neverd::objc {
namespace {
using OwnerKey = std::tuple<std::string, std::string, std::string>;
using MemberKey = std::pair<bool, std::string>;
struct Owner {
  std::optional<std::string> Parents;
  std::map<MemberKey, std::vector<ReceiverMemberDeclaration>> Members;
};
struct Framework {
  std::string Modules;
  std::map<OwnerKey, Owner> Owners;
};
using Catalog = std::map<std::string, Framework>;

// Offsets let the loader map these tables without fixing up every string.
// Zero denotes nullptr. An empty declaration has its own offset.
enum class TextOffset : uint32_t {};
struct OwnerRow {
  TextOffset Provider, Modules, Kind, Name, Category, Arm, X64;
};
struct MemberRow {
  TextOffset Provider, Modules, Kind, Name, Category;
  bool ClassMethod;
  TextOffset Selector, Arm, ArmClass;
  bool ArmSelf;
  TextOffset X64, X64Class;
  bool X64Self;
};
struct OutParameterRow {
  TextOffset Provider, Modules, Kind, Name, Category;
  bool ClassMethod;
  TextOffset Selector;
  unsigned Parameter;
  TextOffset ArmClass, X64Class;
};
#include "PackedReceiverDeclarations.inc"

const char *text(TextOffset Offset) {
  const auto Index = static_cast<uint32_t>(Offset);
  return Index ? reinterpret_cast<const char *>(ReceiverText + Index) : nullptr;
}

Catalog buildCatalog(Arch Architecture) {
  Catalog Result;
  const bool A64 = Architecture == Arch::AArch64;
  for (const auto &D : Owners) {
    const char *Parents = text(A64 ? D.Arm : D.X64);
    if (!Parents)
      continue;
    auto &Framework = Result[text(D.Provider)];
    Framework.Modules = text(D.Modules);
    auto &Owner =
        Framework.Owners[{text(D.Kind), text(D.Name), text(D.Category)}];
    if (Owner.Parents && *Owner.Parents != Parents)
      Owner.Parents = "!";
    else
      Owner.Parents = Parents;
  }
  for (const auto &D : Members) {
    const char *Encoding = text(A64 ? D.Arm : D.X64);
    if (!Encoding)
      continue;
    auto &Framework = Result[text(D.Provider)];
    Framework.Modules = text(D.Modules);
    const char *Selector = text(D.Selector);
    auto Signature = parseObjCMethodEncoding(Selector, Encoding);
    std::string Diagnostic;
    if (Signature) {
      Signature->Origin = SourceFunctionTypeHint::OriginKind::ObjCSDK;
      // Retain fixed-ABI indirect results in the owner-qualified catalog.
      // Ordinary Objective-C lookup still rejects them; a call-site proof of
      // non-null self and private result storage may request them separately.
      if (!assignDarwinFixedSourceABI(*Signature, Architecture, Diagnostic))
        Signature.reset();
    }
    Framework.Owners[{text(D.Kind), text(D.Name), text(D.Category)}]
        .Members[{D.ClassMethod, Selector}]
        .push_back({std::move(Signature), text(A64 ? D.ArmClass : D.X64Class),
                    A64 ? D.ArmSelf : D.X64Self});
  }
  for (const auto &D : OutParameters) {
    const char *Class = text(A64 ? D.ArmClass : D.X64Class);
    if (!Class || !*Class)
      continue;
    auto &Framework = Result[text(D.Provider)];
    Framework.Modules = text(D.Modules);
    auto &Owner =
        Framework.Owners[{text(D.Kind), text(D.Name), text(D.Category)}];
    for (auto &Member : Owner.Members[{D.ClassMethod, text(D.Selector)}])
      Member.OutParameterClasses[D.Parameter] = Class;
  }
  return Result;
}

const Catalog *catalog(Arch Architecture) {
  if (Architecture == Arch::AArch64) {
    static const auto Result = buildCatalog(Arch::AArch64);
    return &Result;
  }
  if (Architecture == Arch::X64) {
    static const auto Result = buildCatalog(Arch::X64);
    return &Result;
  }
  return nullptr;
}

bool active(const BinaryImage &Image, llvm::StringRef Modules) {
  while (!Modules.empty()) {
    const auto [Module, Rest] = Modules.split('|');
    if (llvm::is_contained(Image.DynInfo.NeededLibs, Module))
      return true;
    Modules = Rest;
  }
  return false;
}
} // namespace

bool sdkClassImportProvider(Arch Architecture, llvm::StringRef Class,
                            llvm::StringRef Module) {
  const auto *Catalog = catalog(Architecture);
  if (!Catalog || Class.empty() || Module.empty())
    return false;
  unsigned Matches = 0;
  for (const auto &[Provider, Framework] : *Catalog) {
    const auto Owner = Framework.Owners.find({"class", Class.str(), ""});
    if (Owner == Framework.Owners.end())
      continue;
    if (!Owner->second.Parents || *Owner->second.Parents == "!" ||
        !darwinExportModuleMatches(Framework.Modules, Module))
      return false;
    ++Matches;
  }
  return Matches == 1;
}

ReceiverDeclarations sdkReceiverDeclarations(const BinaryImage &Image,
                                             llvm::StringRef Name,
                                             bool Protocol, bool ClassMethod,
                                             llvm::StringRef Selector) {
  ReceiverDeclarations Result;
  if (Image.Format != BinaryFormat::MachO || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits64)
    return Result;
  const auto *Catalog = catalog(Image.Arch);
  if (!Catalog)
    return Result;
  for (const auto &[Provider, Framework] : *Catalog) {
    if (!active(Image, Framework.Modules))
      continue;
    for (llvm::StringRef Scope : {"class", "category", "protocol"}) {
      if ((Scope == "protocol") != Protocol)
        continue;
      auto It = Framework.Owners.lower_bound({Scope.str(), Name.str(), ""});
      for (; It != Framework.Owners.end(); ++It) {
        const auto &[Kind, OwnerName, Category] = It->first;
        if (Kind != Scope || OwnerName != Name)
          break;
        const auto &Owner = It->second;
        Result.Present = true;
        if (!Owner.Parents || *Owner.Parents == "!") {
          Result.Complete = false;
          continue;
        }
        llvm::StringRef Parents(*Owner.Parents);
        std::string Superclass;
        while (!Parents.empty()) {
          auto [Parent, Rest] = Parents.split('|');
          if (Parent.consume_front("C:") && !Parent.empty() &&
              Kind == "class" && Superclass.empty())
            Superclass = Parent.str();
          else if (Parent.consume_front("P:") && !Parent.empty())
            Result.Protocols.push_back(Parent.str());
          else
            Result.Complete = false;
          Parents = Rest;
        }
        if (Kind == "class") {
          if (Result.Superclass && *Result.Superclass != Superclass)
            Result.Complete = false;
          else
            Result.Superclass = std::move(Superclass);
        }
        auto Member = Owner.Members.find({ClassMethod, Selector.str()});
        if (Member != Owner.Members.end())
          Result.Members.insert(Result.Members.end(), Member->second.begin(),
                                Member->second.end());
      }
    }
  }
  return Result;
}

std::vector<std::string> sdkReceiverSubclasses(const BinaryImage &Image,
                                               llvm::StringRef Name) {
  std::vector<std::string> Result;
  const auto *Catalog = catalog(Image.Arch);
  if (!Catalog)
    return Result;
  const auto Parent = ("C:" + Name).str();
  for (const auto &[Provider, Framework] : *Catalog) {
    if (!active(Image, Framework.Modules))
      continue;
    for (const auto &[Key, Owner] : Framework.Owners) {
      const auto &[Kind, Class, Category] = Key;
      if (Kind != "class" || !Owner.Parents)
        continue;
      llvm::StringRef Parents(*Owner.Parents);
      while (!Parents.empty()) {
        const auto [Edge, Rest] = Parents.split('|');
        if (Edge == Parent)
          Result.push_back(Class);
        Parents = Rest;
      }
    }
  }
  return Result;
}

std::optional<std::string>
sdkSelectorOutParameterClass(const BinaryImage &Image, llvm::StringRef Selector,
                             unsigned Parameter) {
  const auto *Catalog = catalog(Image.Arch);
  if (!Catalog || Selector.empty())
    return std::nullopt;
  std::optional<std::string> Result;
  bool Seen = false;
  for (const auto &[Provider, Framework] : *Catalog) {
    if (!active(Image, Framework.Modules))
      continue;
    for (const auto &[Key, Owner] : Framework.Owners)
      for (const auto &[MemberKey, Members] : Owner.Members) {
        if (MemberKey.second != Selector)
          continue;
        for (const auto &Member : Members) {
          Seen = true;
          const auto Found = Member.OutParameterClasses.find(Parameter);
          if (!Member.Signature || Found == Member.OutParameterClasses.end() ||
              Found->second.empty() || (Result && *Result != Found->second))
            return std::nullopt;
          Result = Found->second;
        }
      }
  }
  return Seen ? Result : std::nullopt;
}
} // namespace neverd::objc

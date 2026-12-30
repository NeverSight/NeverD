//===- LinuxKernelDirectories.cpp - Module-owned guest directories -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Track explicit proc entries and dynamically created sysfs kobjects.
/// The names are guest observations. No host filesystem paths are opened.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;

constexpr llvm::StringRef Proc = "proc_mkdir";
constexpr llvm::StringRef NetDir = "proc_net_mkdir";
constexpr llvm::StringRef NetFile = "proc_create_net_single";
constexpr llvm::StringRef Object = "kobject_create_and_add";
constexpr size_t MaxComponent = 255;
} // namespace

bool KernelDrivers::directoryHelper(llvm::StringRef Name) {
  return Name == Proc || Name == Object || Name == "remove_proc_entry" ||
         Name == "remove_proc_subtree" || Name == "proc_remove" ||
         Name == "kobject_del" || Name == "kobject_put" ||
         Name == "kobject_get" || Name == "kobject_get_unless_zero";
}

llvm::Error KernelDrivers::decodeDirectory(const llvm::json::Object &O) {
  const auto Kind = O.get(Proc)      ? Proc
                    : O.get(NetDir)  ? NetDir
                    : O.get(NetFile) ? NetFile
                                     : Object;
  const auto Field = Kind == NetFile ? "file" : "directory";
  if (auto E = Kind == NetFile
                   ? keys(O, {Kind, "parent", Field, "mode", "show", "data"})
                   : keys(O, {Kind, "parent", Field}))
    return E;
  auto Component = text(O, Kind, MaxComponent);
  if (!Component)
    return Component.takeError();
  auto Parent = number(O.get("parent"), "parent");
  if (!Parent)
    return Parent.takeError();
  auto Handle = number(O.get(Field), Field);
  if (!Handle)
    return Handle.takeError();

  // One literal component only. A decimal entry at the root of procfs
  // belongs to the process namespace.
  if (*Component == "." || *Component == ".." ||
      Component->find('/') != std::string::npos ||
      (Kind == Proc && !*Parent && llvm::all_of(*Component, llvm::isDigit)))
    return failure("invalid directory component");
  if ((*Handle && *Handle == *Parent) ||
      (*Handle >= CacheHandleBase && *Handle - CacheHandleBase < PageSize) ||
      (*Parent >= CacheHandleBase && *Parent - CacheHandleBase < PageSize))
    return failure("invalid directory or parent handle");
  if (auto E = checkHandle(*Handle, "directory"))
    return E;
  if (Kind == NetDir) {
    auto *P = Records.empty() ? nullptr
                              : std::get_if<PerNet>(&Records.back().Resource);
    if (!P || !P->NetSize || !*Parent)
      return failure("proc_net_mkdir requires a parent and a preceding pernet "
                     "namespace layout");
    P->ProcNet = *Parent;
  }

  // A nonzero parent is either an earlier directory or an explicit
  // external root. It cannot double as a different resource or namespace.
  Directory D{*Parent, *Handle, std::nullopt};
  if (Kind == NetFile) {
    auto Mode = number(O.get("mode"), "mode");
    if (!Mode)
      return Mode.takeError();
    auto Show = text(O, "show", 512);
    if (!Show)
      return Show.takeError();
    auto Data = number(O.get("data"), "data");
    if (!Data)
      return Data.takeError();
    if (*Mode > 0777 || !*Parent || Records.empty() ||
        (Records.back().Kind != NetDir && Records.back().Kind != NetFile))
      return failure("invalid proc_create_net_single mode or parent order");
    D.File = Directory::NetFile{std::move(*Show), 0, *Data, unsigned(*Mode)};
  }
  if (*Parent) {
    bool Known = false;
    for (size_t I = 0; I < Records.size(); ++I) {
      const auto &R = Records[I];
      const auto *P = std::get_if<Directory>(&R.Resource);
      if (!P || (P->Parent != *Parent && P->Handle != *Parent))
        continue;
      if (D.File && R.Kind == NetFile && P->Parent == *Parent)
        continue;
      if (R.Kind != (D.File ? NetDir : Kind))
        return failure("directory parent belongs to another namespace");
      Known = true;
      if (P->Handle == *Parent)
        D.ParentIndex = I;
    }
    if (!Known)
      if (auto E = checkHandle(*Parent, "directory parent"))
        return E;
  }
  if (D.File && !D.ParentIndex)
    return failure("proc_create_net_single requires a proc_net_mkdir handle");
  Record R;
  // Both APIs execute in the namespace owner's init callback.
  if (Kind == NetDir || D.File)
    R.Dependency = Records.back().Dependency;
  R.Kind = Kind.str();
  R.Symbol = std::move(*Component);
  R.Resource = std::move(D);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

// fs/proc/generic.c walks children in proc_match order (length, then
// bytes). A subtree disappears from the leaves up.
void KernelDrivers::removeProcTree(Record &Root) {
  const auto Handle = std::get<Directory>(Root.Resource).Handle;
  for (;;) {
    Record *First = nullptr;
    for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
      const auto *D = std::get_if<Directory>(&R.Resource);
      if (!D || !R.active() || D->Parent != Handle)
        continue;
      if (!First || R.Symbol.size() < First->Symbol.size() ||
          (R.Symbol.size() == First->Symbol.size() && R.Symbol < First->Symbol))
        First = &R;
    }
    if (!First)
      break;
    removeProcTree(*First);
  }
  Root.Released = ++Releases;
}

// kobject_del unlinks immediately but leaves the caller's reference
// intact. Final put of an attached object also drops its parent's held
// reference. The dependency chain is bounded by the registration count.
void KernelDrivers::dropObject(Record &R, bool Detach) {
  auto &D = std::get<Directory>(R.Resource);
  if (!Detach) {
    if (--D.References)
      return;
    R.Released = ++Releases;
  }
  if (D.Detached)
    return;
  D.Detached = true;
  if (D.ParentIndex)
    dropObject(Records[*D.ParentIndex], false);
}

llvm::Expected<bool>
KernelDrivers::handleDirectory(KernelServices &Services, ExecutionBackend &CPU,
                               const IntegerABI &ABI, llvm::StringRef Name,
                               llvm::ArrayRef<uint64_t> Args) {
  auto Return = [&](uint64_t Value) -> llvm::Expected<bool> {
    if (auto E = CPU.writeRegister(ABI.info().Result, {Value, 0}))
      return std::move(E);
    return true;
  };
  auto Live = llvm::MutableArrayRef(Records).take_front(Next);
  const bool InNet = PendingCall && PendingCall->perNet();
  const bool MkNet = Name == "_proc_mkdir";
  const bool File = Name == NetFile;
  const bool Create = Name == Proc || Name == Object || MkNet || File;
  // proc_net_mkdir(net, name, parent) is inlined. The imported
  // _proc_mkdir sees (name, mode, parent, net, force_lookup).
  const uint64_t ParentHandle = MkNet || File ? Args[2] : Args[1];
  if (MkNet || File) {
    if (!InNet || PendingCall->Action != DriverCall::NetInit)
      return failure("network proc creation requires a pernet init callback");
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Fourth = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Fourth)
      return Fourth.takeError();
    auto Fifth = ABI.readArgument(CPU, (*SP)[0], 4);
    if (!Fifth)
      return Fifth.takeError();
    if (MkNet) {
      if (uint16_t(Args[1]) || *Fourth != PendingCall->Argument ||
          uint8_t(*Fifth) != 1)
        return failure(
            "proc_net_mkdir mode, namespace or force_lookup mismatch");
    } else {
      if (Next == Records.size() || Records[Next].Kind != NetFile)
        return registrationError(Name,
                                 "missing network proc file or order mismatch");
      const auto &F = *std::get<Directory>(Records[Next].Resource).File;
      if (uint16_t(Args[1]) != F.Mode || *Fourth != F.Address ||
          *Fifth != F.Data)
        return registrationError(
            Name, "network proc file mode, show or data mismatch");
    }
  }
  const bool ByName =
      Name == "remove_proc_entry" || Name == "remove_proc_subtree";
  if (Create || ByName) {
    auto Component = Services.string(CPU, Args[0], MaxComponent + 1);
    if (!Component)
      return Component.takeError();
    const auto Kind =
        InNet
            ? (File || (ByName && ParentHandle !=
                                      std::get<PerNet>(
                                          Records[PendingCall->Index].Resource)
                                          .ProcNet)
                   ? NetFile
                   : NetDir)
        : ByName ? Proc
                 : Name;
    auto Same = llvm::find_if(Live, [&](const Record &R) {
      const auto *D = std::get_if<Directory>(&R.Resource);
      return D && R.Kind == Kind && R.active() && !D->Detached &&
             D->Parent == ParentHandle && R.Symbol == *Component;
    });
    if (ByName) {
      if (Same == Live.end())
        return failure("no matching active proc directory");
      if (Name == "remove_proc_entry") {
        if (llvm::any_of(Live, [&](const Record &R) {
              auto *D = std::get_if<Directory>(&R.Resource);
              return D && R.active() && D->Parent == Same->handle();
            }))
          return failure("remove_proc_entry requires an empty directory");
        Same->Released = ++Releases;
        return true;
      }
      if (auto E = CPU.writeRegister(ABI.info().Result, {0, 0}))
        return std::move(E);
      removeProcTree(*Same);
      return true;
    }

    if (Next == Records.size() || Records[Next].Kind != Kind)
      return registrationError(Name, "missing directory or order mismatch");
    auto &R = Records[Next];
    auto &D = std::get<Directory>(R.Resource);
    if (R.Symbol != *Component || D.Parent != ParentHandle)
      return registrationError(Name, "directory name or parent mismatch");
    if (D.Handle && Same != Live.end())
      return registrationError(Name, "duplicate directory");
    Directory *Parent = nullptr;
    if (D.ParentIndex) {
      auto &P = Records[*D.ParentIndex];
      Parent = &std::get<Directory>(P.Resource);
      if (!P.active() || Parent->Detached)
        return registrationError(Name, "inactive directory parent");
    }
    if (auto E = checkUnmapped(CPU, D.Parent, "directory parent"))
      return std::move(E);
    if (auto E = checkUnmapped(CPU, D.Handle, "directory"))
      return std::move(E);
    if (auto E = CPU.writeRegister(ABI.info().Result, {D.Handle, 0}))
      return std::move(E);
    if (D.Handle && Kind == Object) {
      D.References = 1;
      if (Parent)
        ++Parent->References;
    }
    ++Next;
    return true;
  }

  const bool Get = Name == "kobject_get" || Name == "kobject_get_unless_zero";
  if (!Args[0]) {
    if (Get)
      return Return(0);
    return true;
  }
  auto It = llvm::find_if(Live, [&](const Record &R) {
    return R.active() && R.handle() == Args[0] &&
           R.Kind == (Name == "proc_remove" ? Proc : Object);
  });
  if (It == Live.end())
    return failure("no matching active directory for " + Name);
  if (Name == "proc_remove") {
    removeProcTree(*It);
    return true;
  }
  auto &D = std::get<Directory>(It->Resource);
  if (Get) {
    if (D.References >= INT32_MAX)
      return failure("kobject reference limit");
    if (auto E = CPU.writeRegister(ABI.info().Result, {D.Handle, 0}))
      return std::move(E);
    ++D.References;
    return true;
  }
  const auto Children = llvm::count_if(Live, [&](const Record &R) {
    auto *Child = std::get_if<Directory>(&R.Resource);
    return Child && Child->Parent == D.Handle && !Child->Detached && R.active();
  });
  const bool Detach = Name == "kobject_del";
  if (Detach && (D.Detached || Children))
    return failure("kobject_del requires an attached object without children");
  if (!Detach && D.References <= static_cast<uint32_t>(Children))
    return failure("kobject_put requires a caller reference");
  dropObject(*It, Detach);
  return true;
}

} // namespace neverd::emulation::linux_supervisor

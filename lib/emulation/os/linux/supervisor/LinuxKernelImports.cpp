//===- LinuxKernelImports.cpp - Standalone module input pages ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "LinuxKernelImports.h"

#include "../../../runtime/ExecutionJSONParsing.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace limits::emulation;
constexpr uint64_t MaxObjects = 256, MaxObjectBytes = 64 * 1024;
constexpr uint64_t DataBase =
    OpaqueBase + kLinuxKernelMaxImports * PageSize + PageSize;
static_assert(DataBase + MaxObjects * (MaxObjectBytes + PageSize) <=
              KernelFirmware::Base);
// Direct-map pages reuse the object's ordinary slot as an unmapped physical
// number. Even the lowest supported PAGE_OFFSET places it above the stacks.
static_assert(DataBase + 0x40000000 > ReturnPC + PageSize);
static_assert(KernelFirmware::Base + 0xc0000000 <= UINT32_MAX);

bool validName(llvm::StringRef Name) {
  return !Name.empty() && Name.size() <= 512 && !Name.contains(char(0));
}
} // namespace

llvm::Error LinkedHeapImports::decode(const llvm::json::Value &V,
                                      llvm::StringRef Primary,
                                      llvm::ArrayRef<std::string> Dependencies,
                                      bool HasCaches) {
  const auto *Selections = V.getAsObject();
  if (!Selections || Selections->empty())
    return failure("heap.linked_imports requires an object of module IDs");
  bool UsedCaches = false;
  for (const auto &[Key, Value] : *Selections) {
    const llvm::StringRef ID = Key;
    if (ID != Primary && !llvm::is_contained(Dependencies, ID))
      return failure("unknown heap.linked_imports module: " + ID);
    const auto *Names = Value.getAsArray();
    if (!Names || Names->empty())
      return failure("expected heap functions for module: " + ID);
    auto &Entries = Modules[ID];
    for (const auto &Input : *Names) {
      const auto Name = Input.getAsString();
      if (!Name)
        return failure("expected a heap function name");
      // Only the fixed, non-managed allocator ABIs. In particular, no
      // variable-arity node, custom slab, or device resource calls.
      if (*Name == "kmem_cache_alloc_trace" || *Name == "kmalloc_trace" ||
          *Name == "__kmalloc_cache_noprof") {
        if (!HasCaches)
          return failure(*Name + " requires heap.kmalloc_caches");
        Entries.try_emplace(
            "kmalloc_caches",
            KernelImport{ImportKind::HeapCaches, CacheTableBase, PageSize});
        UsedCaches = true;
      } else if (*Name != "__kmalloc" && *Name != "__kmalloc_noprof" &&
                 *Name != "kfree" && *Name != "kfree_sensitive" &&
                 *Name != "kmemdup" && *Name != "kmemdup_noprof" &&
                 *Name != "kmemdup_nul" && *Name != "kvmemdup" &&
                 *Name != "kvfree" && *Name != "kvfree_sensitive" &&
                 !KernelHeap::bitmapHelper(*Name) &&
                 !KernelHeap::resizeHelper(*Name) &&
                 !KernelHeap::nodeHelper(*Name) &&
                 KernelHeap::vmallocHelper(*Name).empty())
        return failure("unsupported linked heap function: " + *Name);
      if (!Entries.try_emplace(*Name, KernelImport{ImportKind::HeapFunction})
               .second)
        return failure("duplicate linked heap function: " + *Name);
    }
  }
  if (HasCaches && !UsedCaches)
    return failure("kmalloc_caches requires a linked cache allocation call");
  return llvm::Error::success();
}

llvm::Error LinkedHeapImports::checkProvider(const KernelLayout &Kernel) const {
  // Check the kernel before any dependency contributes its own exports.
  for (const auto &Module : Modules)
    for (const auto &Entry : Module.second) {
      const auto E = Kernel.Exports.find(Entry.getKey());
      if (E == Kernel.Exports.end() ||
          E->second.Code != (Entry.second.Kind == ImportKind::HeapFunction))
        return failure(
            "linked heap import requires a matching kernel export: " +
            Entry.getKey());
    }
  return llvm::Error::success();
}

llvm::Error decodeKernelPages(const llvm::json::Value &Value,
                              llvm::StringRef Key, uint64_t MaxBytes,
                              std::vector<uint8_t> &Pages, KernelImport *Data) {
  const auto *T = Value.getAsObject();
  if (!T || !T->get("size"))
    return failure(Key + " requires size");
  if (Data) {
    if (auto E =
            keys(*T, {"size", "bytes_hex", "writable", "i386_page_offset"}))
      return E;
    if (auto E = boolean(*T, "writable", Data->Writable))
      return E;
    if (const auto *Offset = T->get("i386_page_offset")) {
      auto N = number(Offset, "i386_page_offset");
      if (!N)
        return N.takeError();
      // x86 Kconfig's VMSPLIT_1G, 2G_OPT, 2G, 3G_OPT and 3G.
      switch (*N) {
      case 0x40000000:
      case 0x78000000:
      case 0x80000000:
      case 0xb0000000:
      case 0xc0000000:
        Data->I386PageOffset = uint32_t(*N);
        break;
      default:
        return failure("unsupported i386_page_offset");
      }
    }
  } else if (auto E = keys(*T, {"size", "bytes_hex"}))
    return E;
  uint64_t Size = 0;
  if (auto E = positive(*T, "size", Size, MaxBytes))
    return E;
  if (Size % PageSize)
    return failure(Key + " requires whole pages");
  Pages.resize(Size);
  if (T->get("bytes_hex")) {
    auto H = T->getString("bytes_hex");
    if (!H || H->size() % 2 || H->size() / 2 > Size ||
        !llvm::all_of(*H, llvm::isHexDigit))
      return failure("invalid or oversized " + Key + " bytes_hex");
    auto Bytes = llvm::fromHex(*H);
    std::copy(Bytes.begin(), Bytes.end(), Pages.begin());
  }
  return llvm::Error::success();
}

void KernelImports::shareWith(KernelProviders &Providers) const {
  Providers.Declarations = Declarations;
  Providers.ShareImports = true;
  // Each opaque name needs its own unmapped identity across the group.
  // A module-local index could alias two names used in different modules.
  std::map<llvm::StringRef, KernelImport *> Opaque;
  for (auto &D : Providers.Declarations)
    if (D.second.Kind == ImportKind::Opaque)
      Opaque.emplace(D.getKey(), &D.second);
  uint64_t Address = OpaqueBase;
  for (const auto &D : Opaque) {
    D.second->Address = Address;
    Address += PageSize;
  }
}

llvm::Error decodeKernelImports(const llvm::json::Object &O,
                                KernelImports &Imports, uint64_t PerCPUSize,
                                bool I386) {
  if (const auto *Input = O.get("import_kinds")) {
    const auto *Kinds = Input->getAsObject();
    if (!Kinds || Kinds->empty() || Kinds->size() > kLinuxKernelMaxImports)
      return failure("import_kinds requires a bounded, nonempty object");
    for (const auto &[Key, Value] : *Kinds) {
      const auto Kind = Value.getAsString();
      if (!validName(Key) || (Kind != "function" && Kind != "opaque"))
        return failure(
            "import_kinds requires named function or opaque imports");
      Imports.Declarations.try_emplace(
          Key, KernelImport{Kind == "function" ? ImportKind::Function
                                               : ImportKind::Opaque});
    }
  }
  const auto *Input = O.get("import_data");
  if (!Input)
    return llvm::Error::success();
  const auto *Data = Input->getAsObject();
  if (!Data || Data->empty() || Data->size() > MaxObjects ||
      Data->size() + Imports.Declarations.size() > kLinuxKernelMaxImports)
    return failure("import_data requires a bounded, nonempty object");
  // The same input must assign the same addresses independently of the
  // JSON object iteration order. Leave a guard page after each object.
  std::map<std::string, const llvm::json::Value *> Ordered;
  for (const auto &[Key, Value] : *Data) {
    if (!validName(Key) || Imports.Declarations.contains(Key))
      return failure("invalid or conflicting import_data declaration");
    Ordered.emplace(llvm::StringRef(Key).str(), &Value);
  }
  uint64_t Address = DataBase;
  uint32_t PageOffset = 0;
  for (const auto &[Name, Value] : Ordered) {
    // A per-CPU symbol names a slice of existing storage. The guest
    // supplies its base through FS, GS or TPIDR_EL1.
    if (auto *D = Value->getAsObject(); D && D->get("per_cpu_offset")) {
      if (auto E = keys(*D, {"per_cpu_offset", "size"}))
        return E;
      if (!PerCPUSize || !D->get("size"))
        return failure("per_cpu_offset import requires per_cpu and size");
      auto Offset = number(D->get("per_cpu_offset"), "per_cpu_offset");
      if (!Offset)
        return Offset.takeError();
      uint64_t Size = 0;
      if (auto E = positive(*D, "size", Size, PerCPUSize))
        return E;
      if (*Offset > PerCPUSize - Size)
        return failure("per_cpu import exceeds CPU block: " + Name);
      Imports.Declarations.try_emplace(
          Name, KernelImport{ImportKind::PerCPU, *Offset, Size, true});
      continue;
    }
    auto &Bytes = Imports.Pages[Name];
    KernelImport Entry{ImportKind::Data, Address};
    if (auto E = decodeKernelPages(*Value, "import_data", MaxObjectBytes, Bytes,
                                   &Entry))
      return E;
    if (Entry.I386PageOffset) {
      if (!I386)
        return failure("i386_page_offset requires an i386 module");
      if (PageOffset && PageOffset != Entry.I386PageOffset)
        return failure("inconsistent i386_page_offset across imports");
      PageOffset = Entry.I386PageOffset;
      Entry.Address += PageOffset;
    }
    Entry.Size = Bytes.size();
    Imports.Declarations.try_emplace(Name, Entry);
    Imports.MappedBytes += Bytes.size();
    Address += Bytes.size() + PageSize;
  }
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor

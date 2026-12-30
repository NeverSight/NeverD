//===- LinuxKernelParameters.cpp - Guest module parameters ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Prepare standard scalar and array inputs before the loaded boundary.
/// This accepts typed values and never calls a custom parameter setter.
#include "LinuxKernelParameters.h"

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelReader.h"

#include "neverd/modules/ModuleImage.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <set>

namespace neverd::emulation::linux_supervisor {
namespace {
namespace j = llvm::json;

llvm::Expected<uint64_t> scalar(const j::Value &V, llvm::StringRef Type,
                                unsigned Width) {
  if (Type == "bool") {
    if (auto B = V.getAsBoolean())
      return uint64_t(*B);
    return failure("module_parameters bool requires a boolean");
  }
  if (Type == "short" || Type == "int" || Type == "long") {
    auto N = V.getAsInteger();
    if (!N || !llvm::isIntN(8 * Width, *N))
      return failure("module_parameters signed integer out of range");
    return uint64_t(*N);
  }
  auto U = execution_json::number(&V, "module_parameters value");
  if (!U)
    return U.takeError();
  if (!llvm::isUIntN(8 * Width, *U))
    return failure("module_parameters unsigned integer out of range");
  return *U;
}

struct Object {
  uint64_t Address, Size;
};

llvm::Expected<Object> object(const modules::ModuleImage &Module,
                              const KernelLayout &Layout,
                              llvm::StringRef Symbol, uint64_t Align,
                              uint64_t Size, const Section *Within = nullptr) {
  auto S = Module.lookupSymbol(Symbol);
  if (!S)
    return S.takeError();
  if (!*S || (**S).Kind != modules::SymbolKind::Data || !(**S).Size ||
      (Size && (**S).Size != Size))
    return failure(
        "module_parameters requires the expected data symbol and size: " +
        Symbol);
  if (Within && (!Within->contains((**S).Address) ||
                 (**S).Size > Within->Size - ((**S).Address - Within->VA)))
    return failure("module parameter descriptor outside __param: " + Symbol);
  auto A = Layout.resolveSymbol(Symbol, *S);
  if (!A)
    return A.takeError();
  if (!*A || !**A || **A % Align || **A > UINT64_MAX - (**S).Size ||
      Layout.executable(**A))
    return failure("invalid module parameter object: " + Symbol);
  return Object{**A, (**S).Size};
}

bool opaque(const KernelLayout &Layout, llvm::StringRef Name, uint64_t Value) {
  auto It = Layout.DeclaredImports.find(Name.str());
  return It != Layout.DeclaredImports.end() &&
         It->second.Kind == ImportKind::Opaque && It->second.Address == Value;
}
} // namespace

llvm::Expected<KernelParameters> KernelParameters::decode(const j::Value &Input,
                                                          bool I386) {
  using namespace execution_json;
  const auto *List = Input.getAsArray();
  if (!List || List->empty() || List->size() > 64)
    return failure("module_parameters requires 1 to 64 records");
  KernelParameters Out;
  std::set<std::string> Names;
  for (const auto &Item : *List) {
    auto *O = Item.getAsObject();
    if (!O)
      return failure("module_parameters requires objects");
    if (auto E =
            keys(*O, {"name", "type", "storage", "count", "value", "values"}))
      return std::move(E);
    Parameter P;
    auto Name = text(*O, "name", 255);
    if (!Name)
      return Name.takeError();
    if (!Names.insert(*Name).second)
      return failure("duplicate module parameter name");
    P.Name = std::move(*Name);
    P.Storage = P.Name;
    if (O->get("storage")) {
      auto S = text(*O, "storage", 255);
      if (!S)
        return S.takeError();
      P.Storage = std::move(*S);
    }
    auto Type = text(*O, "type", 8);
    if (!Type)
      return Type.takeError();
    P.Type = std::move(*Type);
    if (P.Type == "byte" || P.Type == "bool")
      P.Width = 1;
    else if (P.Type == "short" || P.Type == "ushort")
      P.Width = 2;
    else if (P.Type == "int" || P.Type == "uint")
      P.Width = 4;
    else if (P.Type == "long" || P.Type == "ulong")
      P.Width = I386 ? 4 : 8;
    else
      return failure("unsupported module_parameters type");
    P.Array = O->get("values") != nullptr;
    const auto *Value = O->get("value");
    if (P.Array == bool(Value) || (!P.Array && O->get("count")))
      return failure(
          "module_parameters requires one value or an array of values");
    auto Append = [&](const j::Value &V) -> llvm::Error {
      auto N = scalar(V, P.Type, P.Width);
      if (!N)
        return N.takeError();
      for (unsigned I = 0; I < P.Width; ++I)
        P.Bytes.push_back(uint8_t(*N >> (8 * I)));
      return llvm::Error::success();
    };
    if (P.Array) {
      auto *A = O->getArray("values");
      if (!A || A->empty() || A->size() > 256)
        return failure("module_parameters requires 1 to 256 array elements");
      for (const auto &Element : *A)
        if (auto E = Append(Element))
          return std::move(E);
      if (O->get("count")) {
        auto C = text(*O, "count", 255);
        if (!C)
          return C.takeError();
        P.Count = std::move(*C);
      }
    } else if (auto E = Append(*Value))
      return std::move(E);
    Out.Values.push_back(std::move(P));
  }
  return Out;
}

llvm::Expected<j::Array>
KernelParameters::apply(const modules::ModuleImage &Module,
                        const KernelLayout &Layout, KernelServices &Services,
                        ExecutionBackend &CPU) const {
  j::Array Report;
  if (Values.empty())
    return Report;

  // include/linux/moduleparam.h: the level and flags follow the u16 mode.
  // The final argument union starts at word four on both ILP32 and LP64.
  const auto *Section = Module.image().getSectionByName("__param");
  if (!Section || Section->isExecutable())
    return failure("module_parameters requires an ELF __param section");
  const unsigned W = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  auto Owner = object(Module, Layout, "__this_module", W, 0);
  if (!Owner)
    return Owner.takeError();
  auto Pointer = [&](uint64_t A) {
    return readKernelPointer(CPU, A, Services.Transferred, "module parameter");
  };
  auto Uint = [&](uint64_t A) {
    return readKernelWord<uint32_t>(CPU, A, Services.Transferred,
                                    "module parameter");
  };

  // Validate the whole input before the first write, including aliases
  // between count variables, array storage and other selected objects.
  struct WritePlan {
    uint64_t Address;
    std::vector<uint8_t> Bytes;
  };
  std::vector<WritePlan> Pending;
  std::vector<Object> Targets;
  auto Target = [&](const Object &O, uint64_t Expected) -> llvm::Error {
    if (O.Address != Expected)
      return failure("module_parameters storage pointer mismatch");
    for (const auto &Other : Targets)
      if (O.Address < Other.Address + Other.Size &&
          Other.Address < O.Address + O.Size)
        return failure("overlapping module_parameters destinations");
    auto Writable = CPU.canAccess(O.Address, O.Size, Read | Write);
    if (!Writable)
      return Writable.takeError();
    if (!*Writable)
      return failure("module_parameters requires writable data");
    Targets.push_back(O);
    return llvm::Error::success();
  };
  for (const auto &P : Values) {
    auto D = object(Module, Layout, "__param_" + P.Name, W, 5 * W, Section);
    if (!D)
      return D.takeError();
    auto Name = Pointer(D->Address);
    if (!Name)
      return Name.takeError();
    if (!Layout.range(*Name))
      return failure("module parameter name is outside the module");
    auto K = Services.string(CPU, *Name, 256);
    if (!K)
      return K.takeError();
    if (*K != P.Name)
      return failure("module parameter name mismatch");
    auto Mod = Pointer(D->Address + W);
    if (!Mod)
      return Mod.takeError();
    auto Ops = Pointer(D->Address + 2 * W);
    if (!Ops)
      return Ops.takeError();
    auto Flags = Uint(D->Address + 3 * W);
    if (!Flags)
      return Flags.takeError();
    const unsigned FlagsByte = *Flags >> 24;
    if (*Mod != Owner->Address || ((*Flags >> 16) & 0xff) != 0xff ||
        (FlagsByte & ~2u))
      return failure("module_parameters requires module-owned level -1 "
                     "standard parameters");
    // kernel/params.c:param_check_unsafe checks KERNEL_PARAM_FL_HWPARAM
    // before the setter. Unknown and denied checks both prevent all writes.
    if (FlagsByte & 2) {
      if (!Services.DriverPolicy ||
          !Services.DriverPolicy->ModuleParameters.Status)
        return failure("hardware module parameter requires "
                       "driver_policy.lockdown.module_parameters");
      auto &Check = Services.DriverPolicy->ModuleParameters;
      ++Check.Checks;
      if (*Check.Status)
        return failure("lockdown denied hardware module parameter " + P.Name);
    }
    auto Arg = Pointer(D->Address + 4 * W);
    if (!Arg)
      return Arg.takeError();
    uint64_t Capacity = 1, Storage = *Arg, Setter = *Ops, Count = 0;
    const uint32_t Elements = P.Bytes.size() / P.Width;
    if (P.Array) {
      if (!opaque(Layout, "param_array_ops", *Ops))
        return failure("module_parameters requires opaque param_array_ops");
      auto A = object(Module, Layout, "__param_arr_" + P.Name, W, 8 + 3 * W);
      if (!A)
        return A.takeError();
      if (*Arg != A->Address)
        return failure("module parameter array descriptor mismatch");
      auto Max = Uint(*Arg);
      if (!Max)
        return Max.takeError();
      auto Size = Uint(*Arg + 4);
      if (!Size)
        return Size.takeError();
      if (*Max < Elements || *Size != P.Width)
        return failure(
            "module parameter array capacity or element size mismatch");
      Capacity = *Max;
      auto Num = Pointer(*Arg + 8);
      if (!Num)
        return Num.takeError();
      auto ElementOps = Pointer(*Arg + 8 + W);
      if (!ElementOps)
        return ElementOps.takeError();
      auto Elem = Pointer(*Arg + 8 + 2 * W);
      if (!Elem)
        return Elem.takeError();
      Storage = *Elem;
      Setter = *ElementOps;
      Count = *Num;
      if (bool(Count) != !P.Count.empty())
        return failure("module parameter array count symbol mismatch");
    }
    if (!opaque(Layout, "param_ops_" + P.Type, Setter))
      return failure("module_parameters requires matching opaque param_ops_" +
                     P.Type);
    auto Data = object(Module, Layout, P.Storage, P.Width, Capacity * P.Width);
    if (!Data)
      return Data.takeError();
    if (auto E = Target(*Data, Storage))
      return std::move(E);
    Pending.push_back({Storage, P.Bytes});
    auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
    j::Object Row{{"name", P.Name},
                  {"type", P.Type},
                  {"array", P.Array},
                  {"storage", P.Storage},
                  {"address", Hex(Storage)},
                  {"width", P.Width},
                  {"capacity", Capacity},
                  {"elements", Elements},
                  {"bytes_hex", llvm::toHex(P.Bytes, true)}};
    if (FlagsByte & 2)
      Row["hardware"] = true;
    if (Count) {
      auto N = object(Module, Layout, P.Count, 4, 4);
      if (!N)
        return N.takeError();
      if (auto E = Target(*N, Count))
        return std::move(E);
      auto &B = Pending.emplace_back(WritePlan{Count, std::vector<uint8_t>(4)});
      llvm::support::endian::write32le(B.Bytes.data(), Elements);
      Row["count"] = P.Count;
      Row["count_address"] = Hex(Count);
    }
    Report.push_back(std::move(Row));
  }
  for (const auto &Plan : Pending)
    if (auto E = Services.store(CPU, Plan.Address, Plan.Bytes))
      return std::move(E);
  return Report;
}
} // namespace neverd::emulation::linux_supervisor

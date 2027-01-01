//===- LinuxKernelDeviceTree.cpp - Device tree property helpers ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a device's declared Open Firmware properties. The raw cells are
/// big endian. Raw values and strings share one read-only guest mapping.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using Handle = KernelDeviceTree::Handle;
constexpr size_t MaxNodes = 256, MaxProperties = 4096, MaxKey = 255;
constexpr size_t MaxBytes = 1024 * 1024;
static_assert(KernelDeviceTree::Base + MaxBytes + 8 * MaxProperties + PageSize <
              OpaqueBase);
constexpr uint64_t Invalid = uint64_t(-22), Overflow = uint64_t(-75);
constexpr uint64_t NoData = uint64_t(-61), IllegalSequence = uint64_t(-84);

// i386 passes object, name and output in registers. Later arguments are
// stack words, including the array maximum and the string starting index.
llvm::Expected<uint64_t> argument(ExecutionBackend &CPU, const IntegerABI &ABI,
                                  unsigned Index) {
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  return ABI.readArgument(CPU, (*SP)[0], Index);
}

struct Query {
  enum Operation {
    Present,
    Count,
    Index,
    Variable,
    Fixed,
    Value,
    String,
    Strings,
    Match
  };
  Handle Kind;
  Operation Op;
  unsigned Width = 0;
};

std::optional<Query> query(llvm::StringRef Name) {
  if (Name == "of_get_property")
    return Query{Handle::OFNode, Query::Value};
  Handle Kind;
  if (Name.consume_front("of_property_"))
    Kind = Handle::OFNode;
  else if (Name.consume_front("device_property_"))
    Kind = Handle::Device;
  else if (Name.consume_front("fwnode_property_"))
    Kind = Handle::FirmwareNode;
  else
    return std::nullopt;
  if (Name == "read_bool" || (Kind != Handle::OFNode && Name == "present"))
    return Query{Kind, Query::Present};
  if (Name == "read_string")
    return Query{Kind, Query::String};
  if (Name == "match_string")
    return Query{Kind, Query::Match};
  if (Name ==
      (Kind == Handle::OFNode ? "read_string_helper" : "read_string_array"))
    return Query{Kind, Query::Strings};
  if (Kind == Handle::OFNode) {
    if (Name == "count_elems_of_size")
      return Query{Kind, Query::Count};
    if (Name == "read_u32_index" || Name == "read_u64_index")
      return Query{Kind, Query::Index, Name == "read_u32_index" ? 4u : 8u};
    if (!Name.consume_front("read_variable_"))
      return std::nullopt;
  } else if (!Name.consume_front("read_"))
    return std::nullopt;
  unsigned Width = llvm::StringSwitch<unsigned>(Name)
                       .Case("u8_array", 1)
                       .Case("u16_array", 2)
                       .Case("u32_array", 4)
                       .Case("u64_array", 8)
                       .Default(0);
  if (!Width)
    return std::nullopt;
  return Query{Kind, Kind == Handle::OFNode ? Query::Variable : Query::Fixed,
               Width};
}

llvm::Expected<uint64_t> matchString(KernelServices &Services,
                                     ExecutionBackend &CPU, bool OF,
                                     llvm::StringRef Bytes, uint64_t Argument) {
  // The firmware API counts the whole list first. OF returns on its
  // first match, including when the final string is unterminated.
  if (!OF && Bytes.back() != '\0')
    return IllegalSequence;
  size_t Nul = Bytes.find('\0');
  if (Nul == llvm::StringRef::npos)
    return IllegalSequence;
  auto Needle = Services.string(CPU, Argument, Bytes.size());
  if (!Needle)
    return Needle.takeError();
  uint64_t Index = 0;
  for (size_t Pos = 0;; ++Index) {
    if (Bytes.slice(Pos, Nul) == *Needle)
      return Index;
    Pos = Nul + 1;
    if (Pos == Bytes.size())
      return NoData;
    Nul = Bytes.find('\0', Pos);
    if (Nul == llvm::StringRef::npos)
      return IllegalSequence;
  }
}

llvm::Expected<uint64_t> readStrings(KernelServices &Services,
                                     ExecutionBackend &CPU,
                                     const IntegerABI &ABI, Query Q,
                                     llvm::StringRef Bytes, uint64_t Address,
                                     uint64_t Third) {
  const bool OF = Q.Kind == Handle::OFNode;
  const bool Single = Q.Op == Query::String;
  if (Bytes.empty())
    return OF && Single && Services.Tree.EmptyOFStringIsMalformed
               ? IllegalSequence
               : NoData;
  if (Q.Op == Query::Match)
    return matchString(Services, CPU, OF, Bytes, Third);

  // A null output counts every string, even with a smaller requested size.
  uint64_t Skip = 0, End = UINT64_MAX;
  if (Q.Op == Query::Strings) {
    if (OF) {
      auto Fifth = argument(CPU, ABI, 4);
      if (!Fifth)
        return Fifth.takeError();
      Skip = uint32_t(*Fifth);
      if (Skip > INT32_MAX)
        return failure("negative device_tree string index");
    }
    if (Third) {
      auto Fourth = argument(CPU, ABI, 3);
      if (!Fourth)
        return Fourth.takeError();
      if (*Fourth > ABI.info().wordMax() - Skip)
        return failure("device_tree string range overflows");
      End = Skip + *Fourth;
    }
  } else if (Single && (OF || Third))
    End = 1;

  if (!Third && !(OF && Single)) {
    if (Bytes.back() != '\0')
      return IllegalSequence;
    const size_t Count = Bytes.count('\0');
    if (Count <= Skip)
      return NoData;
    return Single ? 0 : Count - Skip;
  }
  std::vector<uint8_t> Pointers;
  uint64_t Index = 0;
  bool Malformed = false;
  for (size_t Pos = 0; Pos < Bytes.size() && Index < End; ++Index) {
    size_t Nul = Bytes.find('\0', Pos);
    if (Nul == llvm::StringRef::npos) {
      Malformed = true;
      break;
    }
    if (Index >= Skip) {
      size_t Start = Pointers.size();
      Pointers.resize(Start + ABI.info().WordSize);
      if (ABI.info().WordSize == 4)
        llvm::support::endian::write32le(Pointers.data() + Start,
                                         uint32_t(Address + Pos));
      else
        llvm::support::endian::write64le(Pointers.data() + Start,
                                         Address + Pos);
    }
    Pos = Nul + 1;
  }
  // The OF array helper leaves earlier pointers in place on -EILSEQ.
  if (auto E = Services.store(CPU, Third, Pointers))
    return std::move(E);
  if (Malformed)
    return IllegalSequence;
  if (Index <= Skip)
    return NoData;
  return Single ? 0 : Index - Skip;
}
} // namespace

llvm::Expected<KernelDeviceTree>
decodeDeviceTree(const llvm::json::Value &Input, bool I386) {
  const auto *Nodes = Input.getAsArray();
  if (!Nodes || Nodes->empty() || Nodes->size() > MaxNodes)
    return failure("device_tree requires 1 to 256 nodes");
  KernelDeviceTree Tree;
  constexpr std::pair<llvm::StringLiteral, Handle> Types[] = {
      {"device", Handle::Device},
      {"fwnode", Handle::FirmwareNode},
      {"of_node", Handle::OFNode}};
  for (const auto &Node : *Nodes) {
    const auto *O = Node.getAsObject();
    if (!O)
      return failure("expected a device_tree node object");
    if (auto E = keys(*O, {"device", "fwnode", "of_node", "properties"}))
      return std::move(E);
    const size_t Before = Tree.Handles.size();
    for (auto [Key, Kind] : Types) {
      if (!O->get(Key))
        continue;
      auto V = number(O->get(Key), Key);
      if (!V)
        return V.takeError();
      if (!*V || *V > (I386 ? UINT32_MAX : UINT64_MAX) - 4095 ||
          !Tree.Handles.emplace(std::pair{Kind, *V}, Tree.Nodes.size()).second)
        return failure("invalid or duplicate device_tree handle: " + Key);
    }
    if (Tree.Handles.size() == Before)
      return failure("a device_tree node needs a typed guest handle");
    const auto *Properties = O->getObject("properties");
    if (!Properties || Properties->size() > MaxProperties - Tree.Properties)
      return failure("device_tree requires at most 4096 properties");
    auto &Values = Tree.Nodes.emplace_back();
    // Stable addresses are independent of JSON object iteration order.
    std::vector<llvm::StringRef> Names;
    for (const auto &Property : *Properties)
      Names.push_back(Property.first);
    llvm::sort(Names);
    for (llvm::StringRef Name : Names) {
      auto Data = Properties->getString(Name);
      if (Name.empty() || Name.size() > MaxKey || Name == "." || Name == ".." ||
          !llvm::all_of(Name, [](unsigned char C) {
            return C >= 0x21 && C <= 0x7e && C != '/';
          }))
        return failure("invalid device_tree property name");
      if (!Data || Data->size() % 2 ||
          Data->size() / 2 > MaxBytes - Tree.Bytes ||
          !llvm::all_of(*Data, llvm::isHexDigit))
        return failure("device_tree properties require hex data within 1 MiB");
      auto Bytes = llvm::fromHex(*Data);
      Values[Name] = {Tree.Data.size(), Bytes.size()};
      Tree.Data.insert(Tree.Data.end(), Bytes.begin(), Bytes.end());
      // Even an empty flattened property has a non-null value pointer.
      if (Bytes.empty())
        Tree.Data.push_back(0);
      Tree.Data.resize(llvm::alignTo(Tree.Data.size(), 8));
      ++Tree.Properties;
      Tree.Bytes += Bytes.size();
    }
  }
  Tree.Data.resize(llvm::alignTo(Tree.Data.size(), PageSize));
  return Tree;
}

llvm::Expected<uint64_t>
KernelServices::propertyCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                             llvm::StringRef Name, uint64_t Object,
                             uint64_t Key, uint64_t Third) {
  auto Q = query(Name);
  if (!Q)
    return failure("unmodeled kernel import: " + Name);
  auto It = Tree.Handles.find({Q->Kind, Object});
  if (It == Tree.Handles.end())
    return failure("unknown device_tree handle for " + Name);
  auto Property = string(CPU, Key, MaxKey + 1);
  if (!Property)
    return Property.takeError();
  if (Property->size() > MaxKey)
    return failure("unterminated or oversized device_tree property name");
  const auto &Properties = Tree.Nodes[It->second];
  auto Found = Properties.find(*Property);
  if (Q->Op == Query::Present)
    return Found != Properties.end();
  if (Found == Properties.end())
    return Q->Op == Query::Value ? 0 : Invalid;
  const auto [Offset, Length] = Found->second;
  const uint64_t Address = KernelDeviceTree::Base + Offset;
  llvm::ArrayRef<uint8_t> Bytes =
      llvm::ArrayRef(Tree.Data).slice(Offset, Length);
  if (Q->Op == Query::Value) {
    if (Third) {
      uint8_t Size[4];
      llvm::support::endian::write32le(Size, Length);
      if (auto E = store(CPU, Third, Size))
        return std::move(E);
    }
    return Address;
  }
  if (Q->Op == Query::String || Q->Op == Query::Strings ||
      Q->Op == Query::Match)
    return readStrings(*this, CPU, ABI, *Q, llvm::toStringRef(Bytes), Address,
                       Third);
  // An absent output in the firmware API requests an exact element count.
  const bool Fixed = Q->Op == Query::Fixed;
  const uint32_t Width = Q->Op == Query::Count ? uint32_t(Third) : Q->Width;
  if (Q->Op == Query::Count || (Fixed && !Third)) {
    if (!Width || Width > INT32_MAX)
      return failure("invalid device_tree element size");
    return Bytes.size() % Width ? Invalid : Bytes.size() / Width;
  }
  auto Fourth = argument(CPU, ABI, 3);
  if (!Fourth)
    return Fourth.takeError();
  uint64_t Output = Third;
  if (Q->Op == Query::Index) {
    const uint32_t Index = Third;
    if (Index >= UINT32_MAX / Width)
      return failure("device_tree index exceeds the kernel byte range");
    if (Index >= Bytes.size() / Width)
      return Overflow;
    Bytes = Bytes.slice(size_t(Index) * Width, Width);
    Output = *Fourth;
  } else {
    const uint64_t Min = *Fourth;
    uint64_t Max = 0;
    if (!Fixed) {
      auto Fifth = argument(CPU, ABI, 4);
      if (!Fifth)
        return Fifth.takeError();
      Max = *Fifth;
    }
    if (Min > UINT32_MAX / Width || Max > UINT32_MAX / Width)
      return failure("device_tree array exceeds the kernel byte range");
    if (Bytes.size() < Min * Width || (Max && Bytes.size() > Max * Width))
      return Overflow;
    // A zero upper bound copies exactly the minimum. A bounded variable
    // read copies all complete elements, including any beyond the minimum.
    Bytes = Bytes.take_front(Max ? Bytes.size() / Width * Width : Min * Width);
  }
  if (!Bytes.empty()) {
    std::vector<uint8_t> Values(Bytes.begin(), Bytes.end());
    for (size_t I = 0; I < Values.size(); I += Width)
      std::reverse(Values.begin() + I, Values.begin() + I + Width);
    if (auto E = store(CPU, Output, Values))
      return std::move(E);
  }
  return Q->Op == Query::Variable ? Bytes.size() / Width : 0;
}
} // namespace neverd::emulation::linux_supervisor

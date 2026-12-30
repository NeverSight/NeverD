//===- LinuxKernelDMI.cpp - Guest system identifiers and DMI matching -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "LinuxKernelDMI.h"

#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
namespace j = llvm::json;
// include/linux/mod_devicetable.h, enum dmi_field. DMI_NONE occupies
// slot zero and DMI_STRING_MAX separates identifiers from OEM strings.
constexpr llvm::StringLiteral FieldsBySlot[] = {"",
                                                "bios_vendor",
                                                "bios_version",
                                                "bios_date",
                                                "bios_release",
                                                "ec_firmware_release",
                                                "sys_vendor",
                                                "product_name",
                                                "product_version",
                                                "product_serial",
                                                "product_uuid",
                                                "product_sku",
                                                "product_family",
                                                "board_vendor",
                                                "board_name",
                                                "board_version",
                                                "board_serial",
                                                "board_asset_tag",
                                                "chassis_vendor",
                                                "chassis_type",
                                                "chassis_version",
                                                "chassis_serial",
                                                "chassis_asset_tag"};
constexpr unsigned OEMSlot = std::size(FieldsBySlot) + 1;
constexpr size_t MaxString = 4095, MaxOEMStrings = 128;
static_assert(JiffiesBase + PageSize <= KernelDMI::Base);
static_assert(KernelDMI::Base + std::size(FieldsBySlot) * (MaxString + 1) <=
              KernelDeviceTree::Base);

// The four dmi_strmatch records have a tag byte and char substr[79].
constexpr size_t MatchSize = 80, Conditions = 4;
constexpr size_t MaxEntries = 4096;

llvm::Expected<llvm::StringRef> identifier(const j::Value &V) {
  auto S = V.getAsString();
  if (!S || S->size() > MaxString || S->contains(char(0)))
    return failure("expected a bounded DMI string without embedded NUL");
  return *S;
}
} // namespace

llvm::Expected<KernelDMI> KernelDMI::decode(const j::Value &Input) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("dmi requires a guest inventory object");
  KernelDMI Result;
  for (unsigned Slot = 1; Slot < std::size(FieldsBySlot); ++Slot) {
    auto *V = O->get(FieldsBySlot[Slot]);
    if (!V)
      continue;
    auto Text = identifier(*V);
    if (!Text)
      return Text.takeError();
    Result.Fields.emplace(Slot, Result.Data.size());
    Result.Data.insert(Result.Data.end(), Text->begin(), Text->end());
    Result.Data.push_back(0);
  }
  const auto *Strings = O->get("oem_strings");
  if (O->size() != Result.Fields.size() + (Strings != nullptr))
    return failure("unknown DMI inventory field");
  if (Strings) {
    auto *A = Strings->getAsArray();
    if (!A || A->size() > MaxOEMStrings)
      return failure("oem_strings requires a bounded array");
    for (const auto &V : *A) {
      auto Text = identifier(V);
      if (!Text)
        return Text.takeError();
      Result.OEM.emplace(Text->str());
    }
  }
  Result.Data.resize(llvm::alignTo(Result.Data.size(), PageSize));
  return Result;
}

j::Object KernelDMI::report() const {
  j::Object Addresses;
  for (const auto &[Slot, Offset] : Fields)
    Addresses[FieldsBySlot[Slot]] = "0x" + llvm::utohexstr(Base + Offset);
  return j::Object{
      {"addresses", std::move(Addresses)},
      {"oem_strings", "0x" + llvm::utohexstr(OEM.size())},
      {"callbacks_returned", "0x" + llvm::utohexstr(CallbacksReturned)},
      {"mapped_bytes", "0x" + llvm::utohexstr(Data.size())}};
}

bool KernelDMI::handles(llvm::StringRef Name) {
  return Name == "dmi_get_system_info" || Name == "dmi_match" ||
         Name == "dmi_first_match" || Name == "dmi_check_system";
}

llvm::StringRef KernelDMI::value(size_t Offset) const {
  return llvm::StringRef(reinterpret_cast<const char *>(Data.data() + Offset));
}

llvm::Expected<uint64_t> KernelDMI::call(KernelServices &S,
                                         ExecutionBackend &CPU,
                                         llvm::StringRef Name, uint64_t A,
                                         uint64_t B) {
  if (Name == "dmi_get_system_info" || Name == "dmi_match") {
    uint32_t Slot = uint32_t(A);
    if (Slot >= std::size(FieldsBySlot))
      return failure("invalid DMI system information slot");
    auto It = Fields.find(Slot);
    if (Name == "dmi_get_system_info")
      return It == Fields.end() ? 0 : Base + It->second;
    if (It == Fields.end() || !B)
      return (It == Fields.end()) == !B;
    auto Text = value(It->second);
    auto Arg = S.string(CPU, B, Text.size() + 1);
    if (!Arg)
      return Arg.takeError();
    return Text == *Arg;
  }

  return scan(S, CPU, Name == "dmi_first_match", A, 0, 0);
}

llvm::Expected<uint64_t>
KernelDMI::resume(KernelServices &S, ExecutionBackend &CPU, uint32_t Result) {
  const auto Call = *Pending;
  Pending.reset();
  ++CallbacksReturned;
  // dmi_check_system counts the selected entry even when its callback
  // terminates the walk. Read later entries only after a zero return.
  if (Result)
    return Call.Matches;
  return scan(S, CPU, false, Call.Next, Call.Scanned, Call.Matches);
}

llvm::Expected<uint64_t> KernelDMI::scan(KernelServices &S,
                                         ExecutionBackend &CPU, bool First,
                                         uint64_t A, unsigned Start,
                                         unsigned Matches) {
  // drivers/firmware/dmi_scan.c stops at the first DMI_NONE in an entry.
  // dmi_system_id wraps its four matches in two leading pointers
  // (callback, ident) and a final driver_data pointer.
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned WordSize = I386 ? 4 : 8;
  const unsigned MatchOffset = 2 * WordSize;
  const unsigned EntrySize = MatchOffset + Conditions * MatchSize + WordSize;
  const uint64_t AddressMax = I386 ? UINT32_MAX : UINT64_MAX;
  for (unsigned I = Start; I < MaxEntries; ++I, A += EntrySize) {
    if (!A || A % WordSize || A > AddressMax - EntrySize)
      return failure("invalid DMI system ID table");
    bool Matched = true;
    for (unsigned J = 0; J < Conditions; ++J) {
      uint64_t At = A + MatchOffset + J * MatchSize;
      auto Tag = readKernelWord<uint8_t>(CPU, At, S.Transferred, "DMI match");
      if (!Tag)
        return Tag.takeError();
      unsigned Slot = *Tag & 0x7f;
      if (!Slot) {
        if (!J)
          return Matches;
        break;
      }
      if (Slot >= std::size(FieldsBySlot) && Slot != OEMSlot)
        return failure("invalid DMI table slot");
      auto It = Fields.find(Slot);
      if (Slot != OEMSlot && It == Fields.end()) {
        Matched = false;
        break;
      }
      auto Key = S.string(CPU, At + 1, MatchSize - 1);
      if (!Key)
        return Key.takeError();
      if (Key->size() == MatchSize - 1)
        return failure("unterminated DMI match string");
      if (Slot == OEMSlot)
        Matched = OEM.contains(*Key);
      else {
        auto Text = value(It->second);
        Matched = (*Tag & 0x80) ? Text == *Key : Text.contains(*Key);
      }
      if (!Matched)
        break;
    }
    if (!Matched)
      continue;
    if (First)
      return A;
    auto Callback = readKernelPointer(CPU, A, S.Transferred, "DMI callback");
    if (!Callback)
      return Callback.takeError();
    ++Matches;
    if (*Callback) {
      if (Pending)
        return failure("nested DMI match callback");
      Pending = MatchCallback{*Callback, A, A + EntrySize, I + 1, Matches};
      return Matches;
    }
  }
  return failure("DMI table entry limit exhausted");
}
} // namespace neverd::emulation::linux_supervisor

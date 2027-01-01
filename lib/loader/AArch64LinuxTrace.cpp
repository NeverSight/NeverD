//===- AArch64LinuxTrace.cpp - Linked kernel metadata names --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/AArch64LinuxTrace.h"

#include "AArch64LinuxFrames.h"

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSwitch.h"

#include <algorithm>
#include <optional>

namespace neverd {
namespace {

static constexpr llvm::StringLiteral TraceFieldsPrefix = "trace_event_fields_";
static constexpr llvm::StringLiteral TraceClassPrefix = "event_class_";
using NamedObjects = llvm::DenseMap<va_t, const Symbol *>;

// A second declaration of the same object is fine. Conflicting declarations
// for one role at the same VA cannot supply identity in either symbol order.
void recordObject(auto &Objects, const Symbol &S) {
  auto [It, Inserted] = Objects.try_emplace(S.Addr, &S);
  if (!Inserted && It->second &&
      (It->second->Name != S.Name || It->second->Size != S.Size))
    It->second = nullptr;
}

// A merged trace string can lose its own ELF symbol. Require a second
// reference from the same event's named fields array, not just a matching
// string. In the arm64 trace_event_class layouts with and without perf_probe
// the fields_array pointer and self-linked list are fixed relative to the end.
static std::optional<va_t>
mergedTraceSystemField(const BinaryImage &Image, const Symbol &Class,
                       llvm::StringRef Event, va_t System,
                       const NamedObjects &Arrays, size_t &RemainingFields) {
  if (Class.Size != 64 && Class.Size != 72)
    return std::nullopt;
  const auto *Text = Image.readVA(System, Event.size());
  if (!Text)
    return std::nullopt;
  const llvm::StringRef Prefix(reinterpret_cast<const char *>(Text),
                               Event.size());
  const size_t Length = Prefix.find('\0');
  if (!Length || Length == llvm::StringRef::npos || Event[Length] != '_' ||
      Event.take_front(Length) != Prefix.take_front(Length))
    return std::nullopt;
  const auto *Record = Image.readVA(Class.Addr, Class.Size);
  if (!Record)
    return std::nullopt;
  const auto ArrayOffset = Class.Size - 40;
  const va_t ArraySlot = Class.Addr + ArrayOffset;
  const auto *Tail = Record + ArrayOffset;
  if (!Image.DataPtrRelocSlots.count(ArraySlot) ||
      !Image.DataPtrRelocSlots.count(ArraySlot + 16) ||
      !Image.DataPtrRelocSlots.count(ArraySlot + 24) ||
      readLE<uint64_t>(Tail + 16) != ArraySlot + 16 ||
      readLE<uint64_t>(Tail + 24) != ArraySlot + 16)
    return std::nullopt;
  const auto *Array = Arrays.lookup(readLE<uint64_t>(Tail));
  // struct trace_event_fields: two pointers and five ints, then padding.
  // The array ends in an empty record. Charge all scans, including aliases,
  // to the image's finite population of relocated pointer fields.
  constexpr size_t Stride = 40;
  if (!Array || Array->Size < 2 * Stride || Array->Size % Stride ||
      llvm::StringRef(Array->Name).drop_front(TraceFieldsPrefix.size()) !=
          Event)
    return std::nullopt;
  const size_t Count = Array->Size / Stride - 1;
  if (Count > RemainingFields)
    return std::nullopt;
  RemainingFields -= Count;
  const uint8_t *Rows = Image.readVA(Array->Addr, Array->Size);
  if (!Rows || !std::all_of(Rows + Count * Stride, Rows + Array->Size,
                            [](uint8_t Byte) { return !Byte; }))
    return std::nullopt;
  for (size_t Offset = 0; Offset < Count * Stride; Offset += Stride) {
    const auto *Row = Rows + Offset;
    const va_t Type = Array->Addr + Offset;
    // A null type marks the end, and the alternate define_fields union
    // member is a function pointer, never a data name with size/alignment.
    if (!readLE<uint64_t>(Row) || !Image.DataPtrRelocSlots.count(Type))
      return std::nullopt;
    if (readLE<uint64_t>(Row + 8) == System &&
        Image.DataPtrRelocSlots.count(Type + 8) && readLE<uint32_t>(Row + 16) &&
        readLE<uint32_t>(Row + 20))
      return Type + 8;
  }
  return std::nullopt;
}

// TRACE_SYSTEM_VAR must be a C identifier. For the linked "group-name"
// form require an unambiguous group_name symbol, the exact character boundary
// and a group_ event whose relocated probe independently agrees with it.
struct TraceSystems {
  struct System {
    llvm::StringRef Identifier, Prefix;
    bool Confirmed = false;
  };
  llvm::DenseMap<va_t, System> At;
  llvm::DenseMap<llvm::StringRef, va_t> ByName;

  void record(const BinaryImage &Image, const Symbol &S, llvm::StringRef Name) {
    auto [Alias, First] = ByName.try_emplace(Name, S.Addr);
    if (!First && Alias->second != S.Addr)
      Alias->second = InvalidVA;
    auto [I, Inserted] = At.try_emplace(S.Addr, System{Name, {}});
    if (!Inserted) {
      if (I->second.Identifier != Name)
        I->second.Identifier = {};
      return;
    }
    const auto *Text = Image.readVA(S.Addr, S.Size);
    if (Text && !Text[Name.size()]) {
      const llvm::StringRef Value(reinterpret_cast<const char *>(Text),
                                  Name.size());
      if (Value == Name)
        return;
      auto [Group, Part] = Value.split('-');
      if (!Group.empty() && !Part.empty() &&
          llvm::all_of(Group, llvm::isAlnum) &&
          llvm::all_of(Part, llvm::isAlnum) &&
          Name.split('_') == std::pair{Group, Part}) {
        I->second.Prefix = Name.take_front(Group.size() + 1);
        return;
      }
    }
    I->second.Identifier = {};
  }

  bool confirm(va_t Addr, llvm::StringRef Event) {
    auto I = At.find(Addr);
    if (I == At.end() || I->second.Identifier.empty())
      return false;
    auto &Entry = I->second;
    if (!Entry.Prefix.empty() && (!Event.starts_with(Entry.Prefix) ||
                                  ByName.lookup(Entry.Identifier) != Addr))
      return false;
    Entry.Confirmed = true;
    return true;
  }
};

// TRACE_DEFINE_ENUM emits a pointer in the linker-bounded _ftrace_eval_map
// array, and a trace_eval_map named after that pointer. Require the named
// expression, the two relocated fields, and an independently proved event class
// using the same named system. Do not classify other pointers to this string.
struct TraceEvalMaps {
  va_t Start = 0, End = 0;
  llvm::DenseMap<va_t, llvm::StringRef> Records, Pointers;

  void record(const Symbol &S, llvm::StringRef Name) {
    if (!S.Size) {
      if (Name == "__start_ftrace_eval_maps")
        Start = Start ? InvalidVA : S.Addr;
      else if (Name == "__stop_ftrace_eval_maps")
        End = End ? InvalidVA : S.Addr;
      return;
    }
    if (S.Addr % 8 ||
        !((S.Size == 24 && Name.consume_front("__TRACE_SYSTEM_")) ||
          (S.Size == 8 && Name.consume_front("TRACE_SYSTEM_"))) ||
        Name.empty())
      return;
    auto &Index = S.Size == 24 ? Records : Pointers;
    auto [I, Inserted] = Index.try_emplace(S.Addr, Name);
    if (!Inserted && I->second != Name)
      I->second = {};
  }

  // TRACE_DEFINE_ENUM stringifies the token. TRACE_DEFINE_SIZEOF uses the
  // same pair of symbols but stores "sizeof(token)" and its byte count.
  // Only infer the latter for Linux's fixed-width integer typedefs.
  static bool matchesExpression(const BinaryImage &Image, const uint8_t *Row,
                                llvm::StringRef Name) {
    const va_t Address = readLE<uint64_t>(Row + 8);
    const auto *Text = Image.readVA(Address, Name.size() + 1);
    if (!Text)
      return false;
    if (!Text[Name.size()] &&
        llvm::StringRef(reinterpret_cast<const char *>(Text), Name.size()) ==
            Name)
      return true;

    llvm::StringRef Type = Name;
    Type.consume_front("__");
    if (!Type.consume_front("u") && !Type.consume_front("s"))
      return false;
    const auto Size = llvm::StringSwitch<unsigned>(Type)
                          .Case("8", 1)
                          .Case("16", 2)
                          .Case("32", 4)
                          .Case("64", 8)
                          .Default(0);
    if (!Size || readLE<uint64_t>(Row + 16) != Size)
      return false;
    constexpr llvm::StringLiteral Prefix = "sizeof(";
    const size_t Length = Prefix.size() + Name.size() + 1;
    Text = Image.readVA(Address, Length + 1);
    if (!Text || Text[Length])
      return false;
    llvm::StringRef Expr(reinterpret_cast<const char *>(Text), Length);
    return Expr.consume_front(Prefix) && Expr.consume_back(")") && Expr == Name;
  }

  void appendNames(const BinaryImage &Image, const TraceSystems &Systems,
                   std::vector<std::pair<va_t, va_t>> &Fields) const {
    if (!Start || Start >= End || (Start | End) % 8)
      return;
    const auto *Index = Image.readVA(Start, End - Start);
    if (!Index)
      return;
    for (const auto &[Slot, Name] : Pointers) {
      if (Name.empty() || Slot < Start || Slot >= End ||
          !Image.DataPtrRelocSlots.count(Slot))
        continue;
      const va_t Map = readLE<uint64_t>(Index + (Slot - Start));
      if (Records.lookup(Map) != Name || !Image.DataPtrRelocSlots.count(Map) ||
          !Image.DataPtrRelocSlots.count(Map + 8))
        continue;
      const auto *Row = Image.readVA(Map, 24);
      if (!Row)
        continue;
      const va_t System = readLE<uint64_t>(Row);
      if (!Systems.At.lookup(System).Confirmed)
        continue;
      if (matchesExpression(Image, Row, Name))
        Fields.emplace_back(Map, System);
    }
  }
};

// include/linux/moduleparam.h emits an array of struct kernel_param and a
// distinct __param_str_<name> object for each name. Only accept the built-in
// form with a typed ops object, a null module, and a relocated data argument.
struct KernelParams {
  static constexpr size_t RecordSize = 40;
  static constexpr llvm::StringLiteral ParamPrefix = "__param_";
  static constexpr llvm::StringLiteral StringPrefix = "__param_str_";
  static constexpr llvm::StringLiteral ArrayPrefix = "__param_arr_";
  const Section *Records = nullptr;
  va_t Start = 0, End = 0;
  NamedObjects Strings, Ops, Arrays, Rows;
  llvm::DenseSet<va_t> CallbackTargets;

  // Custom callback tables need not have a reserved symbol name. Limit the
  // symbol index to relocated ops fields in the parameter section.
  void prepare(const BinaryImage &Image) {
    for (const auto &S : Image.Sections) {
      if (S.Name != "__param")
        continue;
      if (Records || !S.isReadable() || S.isExecutable() || !S.VA || S.VA % 8 ||
          !S.Size || S.Size % RecordSize || S.Size > InvalidVA - S.VA) {
        Records = nullptr;
        return;
      }
      Records = &S;
    }
    if (!Records)
      return;
    const auto &Slots = Image.DataPtrRelocSlots;
    for (auto It = Slots.lower_bound(Records->VA);
         It != Slots.end() && Records->contains(*It); ++It)
      if ((*It - Records->VA) % RecordSize == 16)
        if (const auto *P = Image.readVA(*It, 8))
          CallbackTargets.insert(readLE<uint64_t>(P));
  }

  void record(const Symbol &S, llvm::StringRef Name) {
    if (!S.Size) {
      if (Name == "__start___param")
        Start = Start ? InvalidVA : S.Addr;
      else if (Name == "__stop___param")
        End = End ? InvalidVA : S.Addr;
    } else if (Name.starts_with(StringPrefix)) {
      recordObject(Strings, S);
    } else if (S.Size == 32 && S.Addr % 8 == 0 &&
               Name.starts_with(ArrayPrefix)) {
      recordObject(Arrays, S);
    } else if (S.Size == 32 && S.Addr % 8 == 0 &&
               (Name.starts_with("param_ops_") ||
                CallbackTargets.contains(S.Addr))) {
      recordObject(Ops, S);
    } else if (S.Size == RecordSize && Name.consume_front(ParamPrefix) &&
               !Name.empty() && Records->contains(S.Addr) &&
               (S.Addr - Records->VA) % RecordSize == 0) {
      recordObject(Rows, S);
    }
  }

  // module_param_array_named wraps the element operations and backing
  // storage in a named kparam_array. This proves only the name until the
  // backing extent agrees as well. Never infer identity for an alias.
  bool validArray(const BinaryImage &Image, va_t Arg,
                  llvm::StringRef Name) const {
    const auto *Array = Arrays.lookup(Arg);
    if (!Array ||
        llvm::StringRef(Array->Name).drop_front(ArrayPrefix.size()) != Name ||
        !Image.DataPtrRelocSlots.count(Arg + 16) ||
        !Image.DataPtrRelocSlots.count(Arg + 24))
      return false;
    const auto *Data = Image.readVA(Arg, 32);
    if (!Data || !readLE<uint32_t>(Data) || !readLE<uint32_t>(Data + 4) ||
        (readLE<uint64_t>(Data + 8) && !Image.DataPtrRelocSlots.count(Arg + 8)))
      return false;
    const va_t Type = readLE<uint64_t>(Data + 16);
    const auto *Element = Ops.lookup(Type);
    return Element &&
           llvm::StringRef(Element->Name).starts_with("param_ops_") &&
           Image.CodePtrRelocSlots.count(Type + 8) &&
           Image.CodePtrRelocSlots.count(Type + 16);
  }

  void appendObjects(const BinaryImage &Image,
                     std::vector<std::pair<va_t, va_t>> &Fields) const {
    if (!Records)
      return;
    const bool Linked =
        Start == Records->VA && End == Records->VA + Records->Size;
    // The linker-delimited array is consumed as struct kernel_param[].
    // For callback and descriptor fields also require a distinct backing
    // object. Check all pending sizes in a single pass, never per parameter.
    struct PendingField {
      va_t Record, Callbacks, Target, Storage;
      uint64_t TargetSize, RequiredSize;
    };
    llvm::SmallVector<PendingField> Pending;
    std::optional<RelocationProvenanceIndex> Relocations;
    for (const auto &[Slot, Row] : Rows) {
      if (!Row)
        continue;
      const auto Name =
          llvm::StringRef(Row->Name).drop_front(ParamPrefix.size());
      const auto *Data = Image.readVA(Slot, RecordSize);
      if (!Data || !Image.DataPtrRelocSlots.count(Slot) ||
          !Image.DataPtrRelocSlots.count(Slot + 16) ||
          !Image.DataPtrRelocSlots.count(Slot + 32) ||
          readLE<uint64_t>(Data + 8) || readLE<uint16_t>(Data + 24) > 0777)
        continue;
      const va_t Callbacks = readLE<uint64_t>(Data + 16);
      const auto *Object = Ops.lookup(Callbacks);
      if (!Object || !Image.CodePtrRelocSlots.count(Callbacks + 8) ||
          !Image.CodePtrRelocSlots.count(Callbacks + 16))
        continue;
      // module_param_call builds __param_ops_<name> with only set/get.
      // Do not treat arbitrary callback tables as typed param_ops_<type>.
      llvm::StringRef OpsName = Object->Name;
      const bool Local = OpsName.consume_front("__param_ops_");
      const bool DefaultLevel = Data[26] == 0xff && !Data[27];
      const va_t Arg = readLE<uint64_t>(Data + 32);
      const bool Array = !Local && OpsName == "param_array_ops";
      const bool Typed = !Local && OpsName.starts_with("param_ops_");
      const bool Custom = !Local && !Array && !Typed;
      if (Local) {
        const auto *Table = Image.readVA(Callbacks, 32);
        if (!Table || OpsName != Name || !DefaultLevel ||
            readLE<uint64_t>(Table) || readLE<uint64_t>(Table + 24))
          continue;
      } else if (Array) {
        if (!DefaultLevel || !Image.CodePtrRelocSlots.count(Callbacks + 24) ||
            !validArray(Image, Arg, Name))
          continue;
      } else if (Custom) {
        // module_param_cb and the level-specific variants accept a
        // private set/get pair. Never retry a malformed reserved form.
        if (!Linked || OpsName.empty() || OpsName.starts_with("__param_") ||
            OpsName.starts_with("param_array_") || Data[27] ||
            (!DefaultLevel && (Data[26] < 1 || Data[26] > 7)))
          continue;
        const auto *Table = Image.readVA(Callbacks, 32);
        if (!Table || readLE<uint64_t>(Table) || readLE<uint64_t>(Table + 24) ||
            readLE<uint64_t>(Table + 8) == readLE<uint64_t>(Table + 16))
          continue;
        if (!Relocations)
          Relocations.emplace(Image);
        if (hasRelocationProvenanceIn(Image, Callbacks, Callbacks + 8,
                                      &*Relocations) ||
            hasRelocationProvenanceIn(Image, Callbacks + 24, Callbacks + 32,
                                      &*Relocations))
          continue;
      }
      const auto *String = Strings.lookup(readLE<uint64_t>(Data));
      // MAX_PARAM_PREFIX_LEN includes the module name and trailing dot.
      if (!String || String->Size <= Name.size() ||
          String->Size - Name.size() - 1 > 64 - sizeof(uint64_t) ||
          llvm::StringRef(String->Name).drop_front(StringPrefix.size()) != Name)
        continue;
      const auto *Text = Image.readVA(String->Addr, String->Size);
      if (!Text || Text[String->Size - 1])
        continue;
      llvm::StringRef Value(reinterpret_cast<const char *>(Text),
                            String->Size - 1);
      // core_param uses an empty prefix, typed ops, level -1 and flags 0.
      if (!(Typed && DefaultLevel && Value == Name) &&
          (!Value.consume_back(Name) || !Value.consume_back(".") ||
           Value.empty() || Value.contains('\0')))
        continue;
      if (Custom) {
        Pending.push_back(
            {Slot, Callbacks, String->Addr, Arg, String->Size, 0});
      } else {
        Fields.emplace_back(Slot, String->Addr);
        if (Array && Linked) {
          const auto *D = Image.readVA(Arg, 32); // checked by validArray
          const uint64_t Bytes =
              uint64_t{readLE<uint32_t>(D)} * readLE<uint32_t>(D + 4);
          Pending.push_back(
              {Slot, Callbacks, Arg, readLE<uint64_t>(D + 24), 32, Bytes});
        }
      }
    }
    if (Pending.empty())
      return;
    llvm::DenseMap<va_t, uint64_t> Sizes;
    for (const auto &Field : Pending)
      Sizes.try_emplace(Field.Storage, 0);
    for (const auto &Extent : Image.ExactDataObjects) {
      auto It = Sizes.find(Extent.Base);
      if (It == Sizes.end() ||
          Extent.Evidence != ExactDataObjectEvidence::ELFObjectSymbol)
        continue;
      auto &Size = It->second;
      Size = !Size || Size == Extent.Size ? Extent.Size : InvalidVA;
    }
    for (const auto &Field : Pending) {
      const uint64_t Size = Sizes.lookup(Field.Storage);
      if (!Size || Size == InvalidVA ||
          (Field.RequiredSize && Size != Field.RequiredSize))
        continue;
      const auto overlaps = [&](va_t Base, uint64_t Length) {
        return Field.Storage < Base ? Base - Field.Storage < Size
                                    : Field.Storage - Base < Length;
      };
      if (!overlaps(Field.Record, RecordSize) &&
          !overlaps(Field.Callbacks, 32) &&
          !overlaps(Field.Target, Field.TargetSize) &&
          !Image.isCodeAddress(Field.Storage))
        Fields.emplace_back(Field.Record + (Field.RequiredSize ? 32 : 0),
                            Field.Target);
    }
  }
};

// Clang CFI can relocate a probe to its .cfi_jt slot. Match the exact
// event identity at the branch destination, not just a plausible name
// at the pointer. Conflicting aliases poison a VA.
struct TraceProbes {
  struct Probe {
    llvm::StringRef Event, Hash;
    uint64_t SlotWidth;
    bool Plain;
  };

  llvm::DenseMap<va_t, Probe> At;
  va_t Start = 0, End = 0;
  std::optional<linux_arm64::CFIJumpSlots> Slots;

  void add(const Symbol &S, llvm::StringRef Name) {
    const uint64_t Width = Name.consume_back(".cfi_jt") ? S.Size : 0;
    llvm::StringRef Hash;
    const size_t Split = Name.find_last_of(".$");
    if (Split != llvm::StringRef::npos && Split && Name.size() - Split == 33 &&
        llvm::all_of(Name.take_back(32), llvm::isHexDigit)) {
      Hash = Name.drop_front(Split);
      Name = Name.take_front(Split);
    }
    auto [It, New] =
        At.try_emplace(S.Addr, Probe{Name, Hash, Width, Hash.empty()});
    if (New)
      return;
    Probe &P = It->second;
    if (P.SlotWidth != Width || P.Event != Name ||
        (!Hash.empty() && !P.Hash.empty() && P.Hash != Hash))
      P.Event = {};
    if (!Hash.empty())
      P.Hash = Hash;
    else
      P.Plain = true;
  }

  bool patchable(const BinaryImage &Image,
                 const AArch64LinuxKernelMetadata &Kernel) const {
    auto Before = [](const auto &Item, va_t PC) { return Item.Site < PC; };
    const auto Jump = llvm::lower_bound(Kernel.JumpLabels, Start, Before);
    return (Jump != Kernel.JumpLabels.end() && Jump->Site < End) ||
           Kernel.mayPatchInstructions(Image, Start, End);
  }

  bool matches(const BinaryImage &Image, va_t PC, llvm::StringRef Event) {
    const auto It = At.find(PC);
    if (It == At.end() || It->second.Event != Event)
      return false;
    const Probe &P = It->second;
    if (!P.SlotWidth)
      return P.Plain;
    if (!Slots) {
      const auto &Kernel = *Image.AArch64LinuxKernel;
      Slots = linux_arm64::readCFIJumpSlots(Image, Kernel, Start, End);
      // A dynamically redirected thunk cannot prove the class identity.
      if (Slots->Width && patchable(Image, Kernel))
        Slots = linux_arm64::CFIJumpSlots{};
    }
    if (!Slots->contains(PC) || Slots->Width != P.SlotWidth)
      return false;
    // readCFIJumpSlots proved a file-backed B at the end of each slot.
    const va_t Branch = PC + Slots->Width - 4;
    const auto Target = branch::a64BranchTarget(
        readLE<uint32_t>(Image.readVA(Branch, 4)), Branch);
    const auto Body = At.find(*Target);
    // Older Clang emits only event$hash and event$hash.cfi_jt. Both
    // must carry the identical suffix. Dotted aliases still need a
    // plain body symbol, and the two spellings cannot corroborate each other.
    return Body != At.end() && !Body->second.SlotWidth &&
           Body->second.Event == Event &&
           (Body->second.Plain || P.Hash.starts_with("$")) &&
           (P.Hash.empty() || Body->second.Hash == P.Hash);
  }
};

std::vector<std::pair<va_t, va_t>> metadataPointers(const BinaryImage &Image,
                                                    bool IncludeRelated) {
  if (!Image.AArch64LinuxKernel || !Image.isELF() || Image.IsRelocatable ||
      !Image.BytePatchRanges.empty())
    return {};
  KernelParams Params;
  if (IncludeRelated)
    Params.prepare(Image);
  // include/trace/stages/init.h emits the system string. trace_events.h
  // initializes the first two fields of each event class to its address
  // and the probe for that class. Require the whole relation, not a string
  // looking like a subsystem name at the next byte after a table.
  TraceSystems Systems;
  TraceEvalMaps EvalMaps;
  TraceProbes Probes;
  NamedObjects Arrays;
  // Aliased field arrays share a scan allowance. Keep declaration order.
  llvm::MapVector<va_t, const Symbol *> Classes;
  for (const Symbol &S : Image.Symbols) {
    if (S.Origin != NameOrigin::Stated || S.IsSection)
      continue;
    if (IncludeRelated && !S.IsFunc) {
      EvalMaps.record(S, S.Name);
      if (Params.Records)
        Params.record(S, S.Name);
    }
    if (!S.Size) {
      if (!S.IsFunc && S.Name == "__cfi_jt_start")
        Probes.Start = Probes.Start ? InvalidVA : S.Addr;
      else if (!S.IsFunc && S.Name == "__cfi_jt_end")
        Probes.End = Probes.End ? InvalidVA : S.Addr;
      continue;
    }
    llvm::StringRef Name = S.Name;
    if (S.IsFunc) {
      if (Name.consume_front("trace_event_raw_event_") && !Name.empty())
        Probes.add(S, Name);
    } else if (Name.consume_front(TraceClassPrefix) && !Name.empty() &&
               S.Size >= 16 && S.Addr % 8 == 0) {
      recordObject(Classes, S);
    } else if (Name.consume_front(TraceFieldsPrefix) && !Name.empty() &&
               S.Addr % 8 == 0) {
      recordObject(Arrays, S);
    } else if (Name.consume_front("str__") &&
               Name.consume_back("__trace_system_name") && !Name.empty() &&
               S.Size == Name.size() + 1) {
      Systems.record(Image, S, Name);
    }
  }
  std::vector<std::pair<va_t, va_t>> Fields;
  size_t RemainingFields = Image.DataPtrRelocSlots.size();
  for (const auto &[Slot, Class] : Classes) {
    if (!Class || !Image.DataPtrRelocSlots.count(Slot) ||
        !Image.CodePtrRelocSlots.count(Slot + 8))
      continue;
    const uint8_t *Data = Image.readVA(Slot, 16);
    if (!Data)
      continue;
    const va_t System = readLE<uint64_t>(Data);
    const auto Event =
        llvm::StringRef(Class->Name).drop_front(TraceClassPrefix.size());
    if (!Probes.matches(Image, readLE<uint64_t>(Data + 8), Event))
      continue;
    const bool Confirmed = Systems.confirm(System, Event);
    if (!Confirmed && Systems.At.contains(System))
      continue;
    const auto NameField = mergedTraceSystemField(Image, *Class, Event, System,
                                                  Arrays, RemainingFields);
    if (NameField)
      Fields.emplace_back(*NameField, System);
    if (Confirmed || NameField)
      Fields.emplace_back(Slot, System);
  }
  EvalMaps.appendNames(Image, Systems, Fields);
  Params.appendObjects(Image, Fields);
  llvm::sort(Fields);
  return Fields;
}

} // namespace

std::vector<std::pair<va_t, va_t>>
aarch64LinuxTraceSystemPointers(const BinaryImage &Image) {
  return metadataPointers(Image, /*IncludeRelated=*/false);
}

std::vector<std::pair<va_t, va_t>>
aarch64LinuxMetadataObjectPointers(const BinaryImage &Image) {
  return metadataPointers(Image, /*IncludeRelated=*/true);
}

} // namespace neverd

//===- AArch64LinuxFunctions.cpp - Embedded kernel entries ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxBranchScan.h"
#include "AArch64LinuxKallsyms.h"
#include "AArch64LinuxKernelInternal.h"
#include "AArch64LinuxVectors.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/AArch64LinuxTargets.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#if defined(NEVERD_ANDROID12_GKI_ABI) || defined(NEVERD_ANDROID12_GKI_BUILD)
#include "neverd/loader/LinuxKernelExports.h"
#endif
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"
#include "neverd/types/BTFTypeImport.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/IntEqClasses.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/DJB.h"
#if defined(NEVERD_ANDROID12_GKI_BUILD)
#include "llvm/Support/SHA256.h"
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <capstone/capstone.h>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::linux_arm64 {

llvm::StringRef unhashedName(llvm::StringRef Name, char Separator) {
  constexpr size_t Digits = 32;
  if (Name.size() > Digits + 1 && Name[Name.size() - Digits - 1] == Separator &&
      llvm::all_of(Name.take_back(Digits), llvm::isHexDigit))
    return Name.drop_back(Digits + 1);
  return Name;
}

namespace {

// Different translation units can each emit a local function under the
// same spelling, leaving one BTF name without an address. A reachable BL
// from a closed body identifies a particular local entry, never its ABI.
// Only consider a single local label for this test. A plain local label
// paired with its dotted hash alias can identify an entry independently.
// Neither case selects a FUNC ID for a repeated name. With a valid
// index but no unique definition, a call also needs a closed callee.
struct LocalCopies {
  // An empty value records a sole strong label with no unique FUNC.
  // Its decompressed name is temporary. Read it again only on success.
  llvm::DenseMap<va_t, llvm::StringRef> Names;
  std::vector<va_t> Called;
  llvm::DenseMap<size_t, llvm::StringRef> Paired;
};

// Partition the sorted text starts by address. Choose a power-of-two
// bucket width from the label count, so even an image with widely scattered
// labels uses at most one bucket per label. Check equality after narrowing
// every search. A nearby instruction is never a hit.
class TextLabels {
  llvm::ArrayRef<va_t> Starts;
  std::vector<size_t> Bounds;
  unsigned Shift = 0;

  size_t bucket(va_t Entry) const { return (Entry - Starts.front()) >> Shift; }

public:
  void build(llvm::ArrayRef<va_t> Text) {
    Bounds.clear();
    Starts = Text;
    if (Starts.empty())
      return;
    Shift = std::bit_width((Starts.back() - Starts.front()) / Starts.size());
    Bounds.reserve(bucket(Starts.back()) + 2);
    for (size_t I = 0; I < Starts.size(); ++I)
      Bounds.resize(bucket(Starts[I]) + 1, I);
    Bounds.push_back(Starts.size());
  }

  std::optional<size_t> find(va_t Entry) const {
    if (Starts.empty() || Entry < Starts.front() || Entry > Starts.back())
      return std::nullopt;
    const auto B = bucket(Entry);
    auto Part = Starts.slice(Bounds[B], Bounds[B + 1] - Bounds[B]);
    const auto It = llvm::lower_bound(Part, Entry);
    if (It == Part.end() || *It != Entry)
      return std::nullopt;
    return It - Starts.begin();
  }
};

// An address in kallsyms can name an arbitrary assembly label. Even BTF
// carries names, not addresses. Join a unique definition to a unique
// text address, borrowing spellings from the validated, file-backed table
// only until we publish the symbols.
struct DefinitionIndex {
  struct Binding {
    llvm::StringRef Name;
    bool Global = false;
    // Accepted directly from a unique strong text definition, before
    // applying any range-derived signature or following a public slot.
    bool Direct = false;
    bool NVHEPair = false;
    uint32_t ID = 0;
  };
  std::shared_ptr<const types::BTFIntegerCallIndex> Types;
  std::vector<Binding> Entries;
  TextLabels ByAddress;
};

DefinitionIndex embeddedDefinitions(const BinaryImage &Image,
                                    const KernelSymbols &Symbols,
                                    const AArch64LinuxKernelMetadata &Kernel,
                                    LocalCopies &Copies) {
  const auto [Begin, End] = Symbols.BTF;
  const auto [RO, ROEnd] = Kernel.ReadOnlyData;
  if (Begin == End || Begin < RO || End > ROEnd)
    return {};
  const auto *Data = fileBytes(Image, Begin, End - Begin);
  if (!Data)
    return {};
  auto Index = types::indexBTFIntegerCalls({Data, size_t(End - Begin)}, 8);
  if (!Index) {
    // Invalid optional type information cannot authenticate any entries.
    llvm::consumeError(Index.takeError());
    return {};
  }
  const size_t Count = Kernel.EmbeddedTextStarts.size();
  std::vector<DefinitionIndex::Binding> Definitions(Count);
  // Only a unique definition has a FUNC ID. Different names may
  // share a prototype, never a FUNC. Use the dense ID for the first
  // text occurrence, leaving the read-only BTF index unchanged.
  std::vector<size_t> First(types::btfTypeCount(**Index), Count);
  llvm::SmallDenseMap<uint32_t, size_t, 16> Aliases;
  const auto RecordUntyped = [&](size_t At, llvm::StringRef Text, bool Global) {
    const auto Entry = Kernel.EmbeddedTextStarts[At];
    const auto [Low, High] = Symbols.CFIJumpTable;
    if ((Entry < Low || Entry >= High) &&
        (Global || Kernel.LocalTextStarts[At]) &&
        !Text.starts_with("__typeid__") && !Text.empty() &&
        llvm::all_of(Text,
                     [](char C) { return llvm::isAlnum(C) || C == '_'; }) &&
        !isLinkerAddress(Text) && !isVectorTable(Text))
      Copies.Names.try_emplace(Entry, llvm::StringRef());
  };
  for (size_t I = 0; I != Count; ++I) {
    Kernel.EmbeddedTextNames->anyName(I, [&](llvm::StringRef Text,
                                             bool Global) {
      uint32_t ID;
      const auto Name = types::btfDefinitionName(**Index, Text, &ID);
      if (!ID) {
        // KVM_NVHE_ALIAS defines a prefixed linker symbol for a host
        // function. A separate FUNC under that name rules out this proof,
        // even if duplicates or linkage prevent using it as a definition.
        auto Host = Text;
        if (Host.consume_front("__kvm_nvhe_") && !Host.empty() &&
            !Host.starts_with("__kvm_nvhe_") &&
            !types::btfHasFunction(**Index, Text)) {
          uint32_t HostID;
          types::btfDefinitionName(**Index, Host, &HostID);
          if (HostID) {
            auto [It, Added] = Aliases.try_emplace(HostID, I);
            if (!Added)
              It->second = Count;
          }
        }
        RecordUntyped(I, Text, Global);
        return false;
      }
      auto &Prior = First[ID];
      if (Prior == Count) {
        Prior = I;
        if (Definitions[I].Name.empty())
          Definitions[I] = {Name, Global, false, false, ID};
      } else if (Prior != I) {
        // The repeated spelling no longer selects a BTF definition.
        // A sole global at either address still qualifies for the same
        // caller and callee checks as a global with no definition.
        if (Definitions[Prior].Name == Name) {
          if (Definitions[Prior].Global)
            RecordUntyped(Prior, Name, true);
          Definitions[Prior] = {};
        }
        if (Global)
          RecordUntyped(I, Name, true);
        if (!llvm::all_of(Name,
                          [](char C) { return llvm::isAlnum(C) || C == '_'; }))
          return false;
        for (size_t At : {Prior, I}) {
          if (Kernel.LocalTextStarts[At])
            Copies.Names.try_emplace(Kernel.EmbeddedTextStarts[At], Name);
          else if (!Name.starts_with("__typeid__") && !isLinkerAddress(Name) &&
                   !isVectorTable(Name) &&
                   Kernel.EmbeddedTextNames->localDefinition(At, Name))
            Copies.Paired.try_emplace(At, Name);
        }
      }
      return false;
    });
  }
  for (const auto &[ID, At] : Aliases)
    if (At != Count && First[ID] == At && Definitions[At].ID == ID &&
        Kernel.EmbeddedTextNames->nvhePair(At, Definitions[At].Name))
      Definitions[At].NVHEPair = true;
  return {std::move(*Index), std::move(Definitions), {}};
}

struct CFISlot {
  Symbol Stub;
  va_t Implementation;
};

struct EmbeddedCFIRun {
  va_t Start = 0, End = 0;
  const uint8_t *Bytes = nullptr;
  llvm::DenseSet<va_t> Targets;

  // Each word in the proven interval is either a branch or a BTI c
  // followed by a branch. Only a word immediately after BTI c is in
  // the interior of a slot. Use the table mapping for this proof even
  // if looking up a single entry finds another overlapping segment.
  std::optional<uint32_t> branchWord(va_t Entry, unsigned Width) const {
    if (Entry < Start || Entry >= End || (Entry - Start) % 4 ||
        Width > End - Entry)
      return std::nullopt;
    const auto *Slot = Bytes + (Entry - Start);
    if (Entry != Start && readLE<uint32_t>(Slot - 4) == aarch64::kBTI_C)
      return std::nullopt;
    if (Width != (readLE<uint32_t>(Slot) == aarch64::kBTI_C ? 8u : 4u))
      return std::nullopt;
    return readLE<uint32_t>(Slot + Width - 4);
  }
};

// Kallsyms can start a Clang CFI table after linker padding, and adjacent
// slots independently choose whether they need BTI c. Prove one complete
// variable-width run before using any member. Once the run starts, a
// malformed member invalidates the table rather than only its neighbours.
EmbeddedCFIRun readEmbeddedCFIRun(const BinaryImage &Image,
                                  const AArch64LinuxKernelMetadata &Kernel,
                                  std::pair<va_t, va_t> Table) {
  const auto [Start, End] = Table;
  EmbeddedCFIRun Run;
  if (!Start || Start >= End || End == InvalidVA || (Start | End) % 4 ||
      Kernel.isReplacementStorage(Start) ||
      kernelTextSize(Kernel, Start, End - Start) != End - Start ||
      Kernel.mayPatchInstructions(Image, Start, End))
    return Run;
  const auto Jump =
      llvm::lower_bound(Kernel.JumpLabels, Start,
                        [](const auto &J, va_t VA) { return J.Site < VA; });
  if (Jump != Kernel.JumpLabels.end() && Jump->Site < End)
    return Run;
  const auto *Bytes = fileBytes(Image, Start, End - Start, true);
  if (!Bytes)
    return Run;
  va_t PC = Start;
  const auto WordAt = [&](va_t At) {
    return readLE<uint32_t>(Bytes + (At - Start));
  };
  while (PC < End && (!WordAt(PC) || WordAt(PC) == aarch64::kNop))
    PC += 4;
  Run.Start = PC;
  Run.Bytes = Bytes + (PC - Start);
  bool Complete = false;
  while (PC < End) {
    const uint32_t First = WordAt(PC);
    if (!First) {
      Complete = llvm::all_of(llvm::ArrayRef(Bytes + (PC - Start), End - PC),
                              [](uint8_t B) { return B == 0; });
      break;
    }
    const unsigned Width = First == aarch64::kBTI_C ? 8 : 4;
    if (End - PC < Width)
      break;
    const va_t Site = PC + Width - 4;
    const uint32_t Word = WordAt(Site);
    if (!branch::A64Branch.matches(Word))
      break;
    const auto Target = branch::a64BranchTarget(Word, Site);
    if (!Target || (*Target >= Start && *Target < End) ||
        Kernel.isReplacementStorage(*Target) ||
        !fileBytes(Image, *Target, 4, true))
      break;
    Run.Targets.insert(*Target);
    PC += Width;
    if (PC == End)
      Complete = true;
  }
  if (!Complete)
    return {};
  Run.End = PC;
  return Run;
}

// Section boundaries stay out of the general text index. A jump slot can
// nevertheless name a real function co-located with one. Check the exact
// alias and landing instruction without promoting the linker assignment.
bool namesBoundaryFunction(const BinaryImage &Image,
                           const AArch64LinuxKernelMetadata &Kernel,
                           const KernelSymbols &Symbols, va_t Target,
                           llvm::StringRef Name) {
  const auto Link = Kernel.LinkerAddresses.find(Target);
  if (Link == Kernel.LinkerAddresses.end() || Name.empty() ||
      isLinkerAddress(Name) || isVectorTable(Name) ||
      Kernel.isReplacementStorage(Target) || Image.DataInCode.contains(Target))
    return false;
  const auto &Section = Link->second.Name;
  if (Section != "_stext" && Section != "_sinittext" && Section != "_einittext")
    return false;
  const auto *Bytes = fileBytes(Image, Target, 4, true);
  if (!Bytes || !isFunctionEntryMarkerWordAArch64(readLE<uint32_t>(Bytes)))
    return false;
  const auto Alias =
      Symbols.textSymbolAtOrBefore(Target, /*LocalLabel=*/false, Name);
  return Alias && Alias->Size >= 4;
}

// Clang CFI jump tables use B or BTI c; B. Check a complete slot and
// the matching implementation spelling outside the table. The linker
// bounds can include padding and the first label can have aliases.
std::optional<CFISlot> embeddedCFISlot(
    const BinaryImage &Image, const AArch64LinuxKernelMetadata &Kernel,
    const KernelSymbols &Symbols, const DefinitionIndex &Definitions,
    size_t Index, std::pair<va_t, va_t> Table, const EmbeddedCFIRun &Run,
    uint32_t First) {
  const va_t Entry = Kernel.EmbeddedTextStarts[Index];
  const unsigned Size = First == aarch64::kBTI_C ? 8 : 4;
  const auto Proof = Run.branchWord(Entry, Size);
  if (!Proof || Size > Table.second - Entry ||
      !Kernel.EmbeddedTextNames->fits(Index, Entry, Size))
    return std::nullopt;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  const va_t Site = Entry + Size - 4;
  if (!Code || Kernel.isReplacementStorage(Site))
    return std::nullopt;
  const uint32_t Word = readLE<uint32_t>(Code + Size - 4);
  if (Word != *Proof)
    return std::nullopt;
  const auto Target = branch::a64BranchTarget(Word, Site);
  if (!Target)
    return std::nullopt;
  const auto Body = Definitions.ByAddress.find(*Target);
  const auto MatchesBody = [&](llvm::StringRef Expected) {
    if (!Body)
      return false;
    if (Definitions.Types && Definitions.Entries[*Body].Name == Expected)
      return true;
    return Kernel.EmbeddedTextNames->supports(*Body, *Target, 0, Expected);
  };
  Symbol Slot;
  const bool Matched =
      Kernel.EmbeddedTextNames->anyName(Index, [&](llvm::StringRef Name, bool) {
        auto Implementation = Name;
        if (Implementation.consume_back(".cfi_jt")) {
          if (!MatchesBody(Implementation) &&
              !namesBoundaryFunction(Image, Kernel, Symbols, *Target,
                                     Implementation))
            return false;
        } else if (!MatchesBody((Name + ".cfi").str()))
          return false;
        Slot.Name = Name.str();
        return true;
      });
  if (!Matched)
    return std::nullopt;
  Slot.Addr = Entry;
  Slot.Size = Size;
  Slot.IsFunc = true;
  return CFISlot{std::move(Slot), *Target};
}

// sys_call_table and compat_sys_call_table contain linked pointers. On
// kernels with Clang CFI these can point at jump slots. Stop at the first
// non-entry since the following kallsyms address can include padding.
llvm::DenseSet<va_t> syscallTargets(const BinaryImage &Image,
                                    const KernelSymbols &Symbols,
                                    const AArch64LinuxKernelMetadata &Kernel) {
  llvm::DenseSet<va_t> Targets;
  const auto [RO, ROEnd] = Kernel.ReadOnlyData;
  for (const auto &[Start, Span] : Symbols.SyscallTables) {
    if (Start % 8 || Start < RO || Start >= ROEnd || Span < 8)
      continue;
    const auto Size = std::min(Span, ROEnd - Start);
    const auto *Data = fileBytes(Image, Start, Size);
    if (!Data)
      continue;
    for (uint64_t At = 0; At + 8 <= Size; At += 8) {
      const auto Linked = readLE<uint64_t>(Data + At);
      if (!Linked || Linked < Symbols.LinkText ||
          Linked - Symbols.LinkText >= InvalidVA - Image.Base)
        break;
      const va_t Target = Image.Base + (Linked - Symbols.LinkText);
      if (!Kernel.hasEmbeddedTextStart(Target))
        break;
      Targets.insert(Target);
    }
  }
  return Targets;
}

// With CONFIG_LOCKDEP disabled, include/linux/lockdep_types.h defines
// two empty structs. The timer, wait-queue and sleeping-lock initializers
// retain name/key in their public declarations even when no code uses
// them. Require both empty definitions and the corresponding public ABI.
uint8_t inactiveLockdepArguments(const types::BTFIntegerCallIndex &Types,
                                 llvm::StringRef Name,
                                 const types::BTFScalarDefinition &D) {
  using Target = types::BTFPointerTarget;
  const auto &Args = D.Parameters;
  if (D.Result.Bytes || (Args.size() != 3 && Args.size() != 5) ||
      Args.back().Name != "key" || Args[Args.size() - 2].Name != "name")
    return 0;
  const auto Object =
      llvm::StringSwitch<llvm::StringRef>(Name)
          .Cases({"init_timer_key", "init_timer_on_stack_key"}, "timer_list")
          .Case("__mutex_init", "mutex")
          .Case("__init_rwsem", "rw_semaphore")
          .Case("__init_waitqueue_head", "wait_queue_head")
          .Case("__init_swait_queue_head", "swait_queue_head")
          .Default({});
  const bool Timer = Object == "timer_list";
  const unsigned Label = Timer ? 3 : 1;
  if (Object.empty() || Args.size() != Label + 2 ||
      !types::btfEmptyStruct(Types, "lock_class_key") ||
      !types::btfEmptyStruct(Types, "lockdep_map") ||
      !types::btfPointsTo(Types, Name, 0, Target::Struct, Object) ||
      !types::btfPointsTo(Types, Name, Label, Target::Integer, "char") ||
      !types::btfPointsTo(Types, Name, Label + 1, Target::Struct,
                          "lock_class_key"))
    return 0;
  if (Timer &&
      (Args[1].Name != "func" || Args[2].Name != "flags" ||
       Args[2].Type.Bytes != 4 || Args[2].Type.Signed || Args[2].Type.Pointer ||
       !types::btfPointsTo(Types, Name, 1, Target::Function, {})))
    return 0;
  return static_cast<uint8_t>(3u << Label);
}

bool isSyscallWrapper(llvm::StringRef Name) {
  if (!Name.consume_front("__arm64_sys_") &&
      !Name.consume_front("__arm64_compat_sys_"))
    return false;
  return !Name.empty() && llvm::all_of(Name, [](char C) {
    return llvm::isAlnum(C) || C == '_';
  });
}

// BTF can retain a different translation unit's function of the same
// name. A comparison of an incoming x0..x7 outside the declared register
// arguments contradicts a fixed scalar prototype. The entry marker or a
// non-writeback access outside that register bank preserves every input.
// No conclusion follows from a parameter going unused.
bool contradictsEntryTest(const BinaryImage &Image,
                          const AArch64LinuxKernelMetadata &Kernel,
                          size_t Index, uint32_t First, size_t Arguments) {
  if (Arguments >= 8)
    return false;
  const va_t Entry = Kernel.EmbeddedTextStarts[Index];
  uint32_t Word = First;
  if (isFunctionEntryMarkerWordAArch64(Word) || Word == aarch64::kBTI_JC ||
      Word == aarch64::kNop ||
      (aarch64::isUnsignedOffsetMemory(Word) && (Word & 31) >= 8)) {
    if (!Kernel.EmbeddedTextNames->fits(Index, Entry, 8))
      return false;
    const auto *Code = fileBytes(Image, Entry, 8, true);
    if (!Code || Kernel.isReplacementStorage(Entry + 4))
      return false;
    Word = readLE<uint32_t>(Code + 4);
  }
  unsigned Reg;
  if (branch::A64CompareBranch.matches(Word) ||
      branch::A64TestBranch.matches(Word))
    Reg = Word & 31;
  else if ((Word & 0x3f80001fu) == 0x3100001fu) // cmp/cmn Wn or Xn, #imm
    Reg = (Word >> 5) & 31;
  else
    return false;
  return Reg < 8 && Reg >= Arguments;
}

// Some labels constrain a declaration without supplying an independent
// register ABI. Keep such labels out of the ordinary group type path.
struct CFIConstraints {
  std::string EnumResult;
  llvm::SmallVector<std::pair<unsigned, unsigned>, 2> Repeated;

  bool empty() const { return EnumResult.empty() && Repeated.empty(); }
  bool matches(const types::BTFIntegerCallIndex &Types,
               llvm::StringRef Name) const {
    return (EnumResult.empty() ||
            types::btfReturnsNamedEnum(Types, Name, EnumResult)) &&
           llvm::all_of(Repeated, [&](auto Pair) {
             return types::btfSamePointerPositions(Types, Name, Pair.first,
                                                   Pair.second);
           });
  }
};

struct CFIGroup {
  va_t Start, End;
  unsigned Stride;
  std::optional<types::BTFScalarDefinition> Signature;
  CFIConstraints Constraints{};
};

llvm::StringRef cfiTag(llvm::StringRef &Encoding) {
  size_t Length;
  if (Encoding.empty() || !llvm::isDigit(Encoding.front()) ||
      Encoding.front() == '0' || Encoding.consumeInteger(10, Length) ||
      Length > Encoding.size() ||
      !llvm::all_of(Encoding.take_front(Length),
                    [](char C) { return llvm::isAlnum(C) || C == '_'; }))
    return {};
  const auto Name = Encoding.take_front(Length);
  Encoding = Encoding.drop_front(Length);
  return Name;
}

// The part of an Itanium C function type with an unambiguous AAPCS64
// integer layout. A length-prefixed tag is meaningful only behind a
// pointer. Never infer an enum or aggregate's layout from its name.
std::optional<types::BTFScalar> cfiScalar(llvm::StringRef &Encoding) {
  bool Pointer = false;
  while (Encoding.consume_front("P")) {
    Pointer = true;
    Encoding.consume_front("V");
    Encoding.consume_front("K");
  }
  if (Encoding.empty())
    return std::nullopt;
  const char Code = Encoding.front();
  if (Pointer && llvm::isDigit(Code)) {
    if (cfiTag(Encoding).empty())
      return std::nullopt;
  } else {
    if (!llvm::StringRef("vbahstijxyml").contains(Code) &&
        !(Pointer && Code == 'c'))
      return std::nullopt;
    Encoding = Encoding.drop_front();
  }
  if (Pointer)
    return types::BTFScalar{8, false, true};
  if (Code == 'v')
    return types::BTFScalar{};
  const uint8_t Bytes = llvm::StringRef("bah").contains(Code) ? 1
                        : Code == 's' || Code == 't'          ? 2
                        : Code == 'i' || Code == 'j'          ? 4
                                                              : 8;
  return types::BTFScalar{Bytes, llvm::StringRef("asilx").contains(Code)};
}

// In Itanium C encodings a tag, a qualified type and a pointer
// each occupy one substitution slot. A built-in type does not. Retain
// only complete pointers seen as the result or a previous parameter.
// Reject partial types, forward references and long sequence IDs.
class CFISubstitutions {
  struct Pointer {
    llvm::StringRef Encoding;
    unsigned ID, Position;
  };
  llvm::SmallVector<Pointer, 8> Pointers;
  unsigned Next = 0;
  bool Duplicate = false;

public:
  std::optional<types::BTFScalar>
  read(llvm::StringRef &Encoding, unsigned Position, CFIConstraints *Check) {
    if (Check && !Position && !Encoding.empty() &&
        llvm::isDigit(Encoding.front())) {
      const auto Tag = cfiTag(Encoding);
      if (Tag.empty())
        return std::nullopt;
      Check->EnumResult = Tag.str();
      ++Next;
      return types::BTFScalar{}; // Placeholder. BTF supplies the result.
    }
    if (Check && Position && Encoding.consume_front("S")) {
      unsigned ID = 0;
      if (!Encoding.empty() && llvm::isDigit(Encoding.front())) {
        ID = 1 + (Encoding.front() - '0');
        Encoding = Encoding.drop_front();
      }
      if (Duplicate || !Encoding.consume_front("_"))
        return std::nullopt;
      for (auto P : Pointers)
        if (P.ID == ID) {
          Check->Repeated.emplace_back(P.Position, Position);
          return types::BTFScalar{8, false, true};
        }
      return std::nullopt;
    }
    const auto Input = Encoding;
    auto T = cfiScalar(Encoding);
    if (!Check || !T || !T->Pointer)
      return T;
    const auto Text = Input.drop_back(Encoding.size());
    for (auto P : Pointers)
      if (P.Encoding == Text) {
        Duplicate = true;
        if (!Check->Repeated.empty())
          return std::nullopt;
      }
    auto Rest = Text;
    while (Rest.consume_front("P")) {
      ++Next;
      const bool V = Rest.consume_front("V");
      if (Rest.consume_front("K") || V)
        ++Next;
    }
    if (llvm::isDigit(Rest.front()))
      ++Next;
    Pointers.push_back({Text, Next - 1, Position});
    return T;
  }
};

// Only register scalars are admissible here. Validate all carriers
// before allocating named parameter records. A check against an existing
// declaration needs no new records.
struct CFIRegisters {
  types::BTFScalar Result;
  std::array<types::BTFScalar, 8> Arguments;
  unsigned Count = 0;

  types::BTFScalarDefinition definition() const {
    types::BTFScalarDefinition D;
    D.Result = Result;
    D.Parameters.resize(Count);
    for (unsigned I = 0; I != Count; ++I)
      D.Parameters[I].Type = Arguments[I];
    return D;
  }
};

std::optional<CFIRegisters> cfiRegisters(llvm::StringRef Encoding,
                                         CFIConstraints *Check = nullptr) {
  CFISubstitutions Types;
  auto Result = Types.read(Encoding, 0, Check);
  if (!Result || Encoding.empty())
    return std::nullopt;
  CFIRegisters D;
  D.Result = *Result;
  if (Encoding == "v")
    return D;
  while (!Encoding.empty()) {
    if (D.Count == D.Arguments.size())
      return std::nullopt;
    auto Param = Types.read(Encoding, D.Count + 1, Check);
    if (!Param || !Param->Bytes)
      return std::nullopt;
    D.Arguments[D.Count++] = *Param;
  }
  return D;
}

std::optional<types::BTFScalarDefinition>
cfiSignature(llvm::StringRef Encoding, CFIConstraints *Check = nullptr) {
  if (const auto D = cfiRegisters(Encoding, Check))
    return D->definition();
  return std::nullopt;
}

// Record widths only for the indirect call verified against the iterator.
void recordTraceWidths(AArch64LinuxKernelMetadata &Kernel, va_t Site,
                       const types::BTFScalarDefinition &D) {
  std::array<uint8_t, 8> Widths{};
  for (unsigned P = 0; P < D.Parameters.size(); ++P)
    Widths[P] = D.Parameters[P].Type.Bytes;
  Kernel.TraceArguments.try_emplace(Site, Widths);
}

struct ModulePrototype {
  unsigned Identity;
  types::BTFScalarDefinition Signature;
  va_t TraceCall = InvalidVA;
};
using ModuleTypes = llvm::DenseMap<va_t, ModulePrototype>;

struct GKIPrototype {
  llvm::StringLiteral Name;
  uint32_t CRC;
  llvm::StringLiteral Type;
  unsigned Identity;
  bool RegistersOnly = false;
};

#if defined(NEVERD_ANDROID12_GKI_BUILD)
namespace android12 {
struct ExportNamespace {
  llvm::StringLiteral Name, Namespace;
  uint32_t CRC;
};
struct TraceDeclaration {
  llvm::StringLiteral Event, Type;
  uint8_t Bools;
  bool Restricted;
  bool RequiresConfig = false;
};
struct SourceDefinition {
  llvm::StringLiteral Name, Type;
  unsigned Unit;
  enum Role { External, Weak, Slot, Internal, Anchor } Kind;
};

struct NameIndex {
  unsigned Header, Source;
  uint32_t Hash;
};
#include "AArch64GKIHeaders.inc"

// Only the matching Module.symvers states export namespaces. An ABI
// corpus without this information does not require the empty namespace.
bool matchesNamespace(const LinuxKernelExport &E) {
  const auto *It =
      llvm::lower_bound(Qualified, E.Name,
                        [](const auto &N, auto Name) { return N.Name < Name; });
  if (It == std::end(Qualified) || It->Name != E.Name)
    return E.Namespace.empty();
  return E.Namespace == It->Namespace && E.Version == It->CRC;
}

// Encoded indices start at one. The generator always leaves an empty
// slot and follows the same probe order. Resolve collisions by checking
// the full spelling before reading either declaration.
const NameIndex *lookup(llvm::StringRef Name) {
  constexpr size_t Mask = std::size(Names) - 1;
  const uint32_t Hash = llvm::djbHash(Name);
  size_t Slot = Hash & Mask;
  while (true) {
    const auto &Entry = Names[Slot];
    if (!Entry.Header && !Entry.Source)
      return nullptr;
    if (Entry.Hash == Hash &&
        (Entry.Header ? HeaderTypes[Entry.Header].Name
                      : SourceTypes[Entry.Source].Name) == Name)
      return &Entry;
    Slot = (Slot + 1) & Mask;
  }
}
} // namespace android12
#endif

const GKIPrototype *findPrototype(llvm::ArrayRef<GKIPrototype> Table,
                                  llvm::StringRef Name) {
#if defined(NEVERD_ANDROID12_GKI_BUILD)
  if (Table.data() == android12::HeaderTypes &&
      Table.size() == std::size(android12::HeaderTypes)) {
    const auto *Ref = android12::lookup(Name);
    return Ref && Ref->Header ? &Table[Ref->Header] : nullptr;
  }
#endif
  const auto It = llvm::lower_bound(
      Table, Name, [](const auto &D, auto N) { return D.Name < N; });
  return It != Table.end() && It->Name == Name ? &*It : nullptr;
}

#if defined(NEVERD_ANDROID12_GKI_ABI) || defined(NEVERD_ANDROID12_GKI_BUILD)
// The module interface is a build input, never an image-side lookup. A
// declaration needs both a versioned PREL32 export and the exact, unaliased
// global T at its destination. Do not infer any new entries from exports.
void collectModuleTypes(const BinaryImage &Image,
                        const AArch64LinuxKernelMetadata &Kernel,
                        std::pair<va_t, va_t> CFI,
                        const llvm::DenseMap<va_t, size_t> &Published,
                        ModuleTypes &Exports,
                        llvm::ArrayRef<LinuxKernelExport> Entries,
                        llvm::ArrayRef<GKIPrototype> ABI) {
  const auto &Starts = Kernel.EmbeddedTextStarts;
  Exports.reserve(std::min(ABI.size(), Entries.size()));
  for (const auto &E : Entries) {
    const va_t Entry = E.Address;
    if (!E.Version || (Entry >= CFI.first && Entry < CFI.second) ||
        Published.contains(Entry) || Kernel.RoutineABIs.contains(Entry) ||
        !Kernel.hasEmbeddedFunctionStart(Entry))
      continue;
    const auto *It = findPrototype(ABI, E.Name);
    if (!It || !It->CRC || It->CRC != *E.Version || Exports.contains(Entry))
      continue;
    const auto Pos = llvm::lower_bound(Starts, Entry);
    if (Pos == Starts.end() || *Pos != Entry)
      continue;
    const size_t I = Pos - Starts.begin();
    if (!Kernel.EmbeddedTextNames->anyName(I,
                                           [&](llvm::StringRef N, bool Global) {
                                             return Global && N == E.Name;
                                           }))
      continue;
    if (auto D = cfiSignature(It->Type)) {
      const auto First = readLE<uint32_t>(Image.readVA(Entry, 4));
      if (!contradictsEntryTest(Image, Kernel, I, First, D->Parameters.size()))
        Exports.try_emplace(Entry,
                            ModulePrototype{It->Identity, std::move(*D)});
    }
  }
}

void applyModuleTypes(AArch64LinuxKernelMetadata &Kernel, ModuleTypes &Exports,
                      const llvm::DenseMap<va_t, va_t> &Slots,
                      std::vector<std::pair<va_t, va_t>> &Forwarders) {
  // The interface can only fill a gap. Preserve the image's own CFI proof.
  auto &Defs = Kernel.ScalarDefinitions;
  const size_t Known = Defs.size();
  for (auto &[Entry, D] : Exports) {
    const auto End = Defs.begin() + Known;
    const auto Prior =
        std::lower_bound(Defs.begin(), End, Entry,
                         [](const auto &Def, va_t A) { return Def.first < A; });
    if (Prior == End || Prior->first != Entry) {
      // An image declaration also takes precedence at the callback.
      if (D.TraceCall != InvalidVA)
        recordTraceWidths(Kernel, D.TraceCall, D.Signature);
      // The group proofs are complete. Only a newly accepted declaration
      // can type its own slot. Never replace a declaration at either end.
      auto Slot = Slots.find(Entry);
      if (Slot != Slots.end() && Slot->second != InvalidVA) {
        const auto It = std::lower_bound(
            Defs.begin(), End, Slot->second,
            [](const auto &Def, va_t A) { return Def.first < A; });
        if (It == End || It->first != Slot->second)
          Forwarders.emplace_back(Slot->second, Entry);
      }
      Defs.emplace_back(Entry, std::move(D.Signature));
    }
  }
  const auto ByEntry = [](const auto &A, const auto &B) {
    return A.first < B.first;
  };
  std::sort(Defs.begin() + Known, Defs.end(), ByEntry);
  std::inplace_merge(Defs.begin(), Defs.begin() + Known, Defs.end(), ByEntry);
}
#endif

// A typeid label gives the start, never the length, of a Clang CFI group.
// Require the checker's address subtraction, alignment rotation, unsigned
// bound and both exits. Only complete scalar types qualify.
std::vector<CFIGroup> checkedCFIGroups(const BinaryImage &Image,
                                       const KernelSymbols &Symbols,
                                       const AArch64LinuxKernelMetadata &Kernel,
                                       const AlternativeExclusions &Excluded,
                                       bool HasBTF) {
  const auto [Table, Limit] = Symbols.CFIJumpTable;
  const auto [Check, Size] = Symbols.CFICheck;
  if (Table >= Limit || Size < 28 || Check % 4 ||
      !Kernel.supportsTextLabel(Check, "__cfi_check", Size))
    return {};
  const auto *Bytes = fileBytes(Image, Check, Size, true);
  // The same instructions must implement both the check and the slots
  // in every boot configuration.
  const auto Intersects = [&](va_t Begin, va_t End) {
    return (Begin < Check + Size && Check < End) ||
           (Begin < Limit && Table < End);
  };
  const auto Overlaps = [&](const auto &R) {
    return Intersects(R.first, R.second);
  };
  if (!Bytes || llvm::any_of(Kernel.ReplacementRanges, Overlaps) ||
      llvm::any_of(Excluded.Data, Overlaps) ||
      llvm::any_of(Excluded.Control, Overlaps) ||
      llvm::any_of(Kernel.Alternatives,
                   [&](const auto &A) {
                     return Intersects(A.Site, A.continuation());
                   }) ||
      llvm::any_of(Kernel.JumpLabels, [&](const auto &J) {
        return Intersects(J.Site, J.Site + 4);
      }))
    return {};
  const auto Word = [&](uint64_t At) { return readLE<uint32_t>(Bytes + At); };
  const auto Exits = [&](uint64_t Success, uint64_t Failure) {
    if (Success > Size - 4 || Failure > Size - 8)
      return false;
    // Older builds save and authenticate LR only along the failure
    // edge. Check the whole call and return, including the writebacks.
    if (Word(Failure) == 0xd503233f) { // paciasp
      if (Failure > Size - 28 || Word(Success) != 0xd65f03c0 ||
          Word(Failure + 4) != 0xf81f0ffe || // str x30, [sp, #-16]!
          Word(Failure + 8) != 0xaa0203e0 || // mov x0, x2
          !branch::A64BranchLink.matches(Word(Failure + 12)) ||
          Word(Failure + 16) != 0xf84107fe || // ldr x30, [sp], #16
          Word(Failure + 20) != 0xd50323bf || Word(Failure + 24) != 0xd65f03c0)
        return false;
      const auto Handler =
          branch::a64BranchTarget(Word(Failure + 12), Check + Failure + 12);
      return Handler &&
             Kernel.supportsTextLabel(*Handler, "__cfi_check_fail", 4);
    }
    if (Word(Failure) != 0xaa0203e0) // mov x0, x2
      return false;
    Failure += 4;
    if (Word(Success) == 0xd50323bf) { // autiasp
      if (Success > Size - 8 || Failure > Size - 8 ||
          Word(Failure) != 0xd50323bf)
        return false;
      Success += 4;
      Failure += 4;
    }
    if (Word(Success) != 0xd65f03c0 ||
        !branch::A64Branch.matches(Word(Failure)))
      return false;
    const auto Handler =
        branch::a64BranchTarget(Word(Failure), Check + Failure);
    return Handler && Kernel.supportsTextLabel(*Handler, "__cfi_check_fail", 4);
  };
  std::vector<CFIGroup> Groups;
  llvm::StringSet<> Types;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  for (uint64_t I = 0; I <= Size - 12; I += 4) {
    // Several groups can share a test. Only follow one unconditional
    // B immediately after ADRP/ADD. Keep the whole test in this checker
    // and use the actual branch PCs for both exits.
    uint64_t Test = I + 8;
    if (branch::A64Branch.matches(Word(Test))) {
      const auto Target = branch::a64BranchTarget(Word(Test), Test);
      if (!Target || *Target > Size - 8)
        continue;
      Test = *Target;
    }
    const bool Single = Word(Test) == 0xeb08003f; // cmp x1, x8
    if (!Single && Word(Test) != 0xcb080028)      // sub x8, x1, x8
      continue;
    const unsigned Length = Single ? 8 : 20;
    if (Test > Size - Length ||
        (Test != I + 8 && Test < I + 12 && Test + Length > I))
      continue;
    const auto Begin = bootDataAddress(Word(I), Word(I + 4), Check + I, 8);
    if (!Begin || *Begin < Table || *Begin >= Limit || *Begin % 4)
      continue;
    const auto Pos = llvm::lower_bound(Starts, *Begin);
    if (Pos == Starts.end() || *Pos != *Begin)
      continue;
    unsigned Stride;
    uint64_t Span;
    if (Single) {
      // A direct equality check covers exactly one labelled slot.
      // Its branch (and optional landing pad) is verified separately.
      const auto Cond = Word(Test + 4);
      if ((Cond & ~branch::A64ConditionalBranchOffset.mask()) != 0x54000001 ||
          !Exits(Test + 8,
                 Test + 4 + *branch::a64ConditionalBranchDisplacement(Cond)))
        continue;
      const auto First = readLE<uint32_t>(Image.readVA(*Begin, 4));
      Stride = First == aarch64::kBTI_C ? 8 : 4;
      Span = Stride;
    } else {
      const uint32_t Rotate = Word(Test + 4), Compare = Word(Test + 8);
      const uint32_t Cond = Word(Test + 12), Fail = Word(Test + 16);
      if ((Rotate != 0x93c80908 && Rotate != 0x93c80d08) || // ror x8, x8, #2/3
          (Compare & ~branch::A64AddImm12.mask()) != 0xf100011f ||
          (Cond & ~branch::A64ConditionalBranchOffset.mask()) != 0x54000003 ||
          !branch::A64Branch.matches(Fail))
        continue;
      Stride = Rotate == 0x93c80908 ? 4 : 8;
      Span = Stride * branch::A64AddImm12.extract(Compare);
      const auto Failure = branch::a64BranchTarget(Fail, Test + 16);
      if (!Failure ||
          !Exits(Test + 12 + *branch::a64ConditionalBranchDisplacement(Cond),
                 *Failure))
        continue;
    }
    if (*Begin % Stride || !Span || Span > Limit - *Begin)
      continue;
    llvm::SmallString<32> Encoding;
    bool Labelled = false;
    const bool Multiple = Kernel.EmbeddedTextNames->anyName(
        Pos - Starts.begin(), [&](llvm::StringRef Name, bool) {
          if (!Name.consume_front("__typeid__"))
            return false;
          if (Labelled)
            return true;
          Labelled = true;
          if (Name.consume_front("ZTSF") && Name.consume_back("E_global_addr"))
            Encoding = Name;
          return false;
        });
    if (Multiple || (Single && !Labelled))
      continue;
    // Some links keep the check and all its slots, but no
    // typeid label. Keep the range pending until the slots are validated.
    // An unsupported encoding is not a missing label.
    if (!Labelled && (HasBTF || (Kernel.Android12 && !Symbols.HasBTFLabel))) {
      Groups.push_back({*Begin, *Begin + Span, Stride, std::nullopt});
      continue;
    }
    CFIConstraints CheckType;
    auto Signature = cfiSignature(Encoding, HasBTF ? &CheckType : nullptr);
    if (!Signature)
      continue;
    if (!Types.insert(Encoding).second)
      return {};
    Groups.push_back({*Begin, *Begin + Span, Stride, std::move(*Signature),
                      std::move(CheckType)});
  }
  llvm::sort(Groups, [](const CFIGroup &A, const CFIGroup &B) {
    return A.Start < B.Start;
  });
  for (size_t I = 1; I < Groups.size(); ++I)
    if (Groups[I].Start < Groups[I - 1].End)
      return {};
  return Groups;
}

const CFIGroup *groupAt(llvm::ArrayRef<CFIGroup> Groups, va_t Slot) {
  auto It = llvm::upper_bound(
      Groups, Slot, [](va_t S, const CFIGroup &G) { return S < G.Start; });
  if (It == Groups.begin())
    return nullptr;
  const auto &G = *std::prev(It);
  return Slot < G.End && !((Slot - G.Start) % G.Stride) ? &G : nullptr;
}

// Public Linux 5.10 prototypes, using the same C type alphabet as the
// labels. Keep distinct pointees distinct while checking agreement. The
// generated BPF_CALL entry takes five u64 registers even when the C helper
// it calls takes fewer. No single spelling gives a group its type.
llvm::StringRef linuxCFIType(llvm::StringRef Name) {
  return llvm::StringSwitch<llvm::StringRef>(Name)
      .Cases({"__rcu_read_lock", "__rcu_read_unlock"}, "vv")
      .Cases({"rcu_gp_is_normal", "rcu_gp_is_expedited"}, "bv")
      .Cases({"zlib_inflate_workspacesize", "zlib_deflate_dfltcc_enabled"},
             "iv")
      .Cases({"pm_generic_suspend", "pm_generic_resume"}, "iP6device")
      .Cases({"device_del", "device_release_driver"}, "vP6device")
      // linux/device.h, linux/platform_device.h and linux/kobject.h
      .Cases({"device_show_int", "device_show_bool"},
             "lP6deviceP16device_attributePc")
      .Cases({"device_store_int", "device_store_bool"},
             "lP6deviceP16device_attributePKcm")
      .Cases({"platform_device_add", "platform_device_register"},
             "iP15platform_device")
      .Cases({"kobject_del", "kobject_put"}, "vP7kobject")
      .Cases({"irq_chip_ack_parent", "irq_chip_eoi_parent"}, "vP8irq_data")
      .Cases({"delayed_work_timer_fn", "kthread_delayed_work_timer_fn"},
             "vP10timer_list")
      .Cases({"genphy_suspend", "genphy_resume"}, "iP10phy_device")
      .Cases({"free_netdev", "unregister_netdev"}, "vP10net_device")
      .Cases({"sk_set_memalloc", "sk_clear_memalloc"}, "vP4sock")
      // Workqueues, RCU callbacks and kernel threads.
      .Cases({"wb_workfn", "phy_state_machine"}, "vP11work_struct")
      .Cases({"wakeme_after_rcu", "__put_task_struct_rcu_cb"}, "vP8rcu_head")
      .Cases({"workqueue_prepare_cpu", "workqueue_offline_cpu"}, "ij")
      .Cases({"kthread_worker_fn", "kthreadd"}, "iPv")
      // File operations, mount contexts and seq_file callbacks.
      .Cases({"kfree_link", "page_put_link"}, "vPv")
      .Cases({"generic_file_read_iter", "generic_file_write_iter"},
             "lP5kiocbP8iov_iter")
      .Cases({"generic_file_mmap", "generic_file_readonly_mmap"},
             "iP4fileP14vm_area_struct")
      .Cases({"deactivate_super", "deactivate_locked_super"}, "vP11super_block")
      .Cases({"ramfs_init_fs_context", "shmem_init_fs_context"},
             "iP10fs_context")
      .Cases({"ttm_page_alloc_debugfs", "ttm_dma_page_alloc_debugfs"},
             "iP8seq_filePv")
      .Cases({"tcp_seq_start", "udp_seq_start"}, "PvP8seq_filePx")
      .Cases({"tcp_seq_next", "udp_seq_next"}, "PvP8seq_filePvPx")
      .Cases({"tcp_seq_stop", "udp_seq_stop"}, "vP8seq_filePv")
      .Cases({"drm_ioctl", "drm_compat_ioctl"}, "lP4filejm")
      // Device lifetimes and bus operations.
      .Cases({"devres_add", "devm_memunmap"}, "vP6devicePv")
      .Cases({"component_bind_all", "devres_release_group"}, "iP6devicePv")
      .Cases({"usb_init_urb", "usb_free_urb"}, "vP3urb")
      .Cases({"usb_gadget_giveback_request", "usb_ep_free_request"},
             "vP6usb_epP11usb_request")
      .Cases({"hid_hw_stop", "hid_hw_close"}, "vP10hid_device")
      .Cases({"pci_num_vf", "pci_vfs_assigned"}, "iP7pci_dev")
      .Cases({"tty_hangup", "tty_kref_put"}, "vP10tty_struct")
      .Cases({"snd_soc_bytes_get", "snd_soc_bytes_put"},
             "iP12snd_kcontrolP18snd_ctl_elem_value")
      .Cases({"snd_soc_info_volsw", "snd_soc_info_enum_double"},
             "iP12snd_kcontrolP17snd_ctl_elem_info")
      // Network setup, namespace and packet callbacks.
      .Cases({"nf_defrag_ipv4_enable", "nf_defrag_ipv6_enable"}, "iP3net")
      .Cases({"__put_net", "nf_unregister_queue_handler"}, "vP3net")
      .Cases({"netif_device_attach", "netif_device_detach"}, "vP10net_device")
      .Cases({"register_netdev", "register_netdevice"}, "iP10net_device")
      .Cases({"ip_output", "ip6_output"}, "iP3netP4sockP7sk_buff")
      .Cases({"fib_nl_delrule", "fib_nl_newrule"},
             "iP7sk_buffP8nlmsghdrP15netlink_ext_ack")
      // Kernel initialization and timekeeping.
      .Cases({"profile_setup", "noirqdebug_setup"}, "iPc")
      .Cases({"ktime_get_mono_fast_ns", "ktime_get_real_fast_ns"}, "yv")
      .Cases({"netif_rx", "netif_receive_skb"}, "iP7sk_buff")
      .Cases({"clear_inode", "unlock_new_inode"}, "vP5inode")
      .Cases({"nonseekable_open", "stream_open"}, "iP5inodeP4file")
      // Linux file operations. loff_t is signed long long on arm64.
      .Cases({"debugfs_attr_read", "seq_read"}, "lP4filePcmPx")
      .Cases({"debugfs_attr_write", "simple_attr_write"}, "lP4filePKcmPx")
      .Cases({"drm_getmagic", "drm_authmagic"}, "iP10drm_devicePvP8drm_file")
      .Cases({"proc_dostring", "proc_dointvec"}, "iP9ctl_tableiPvPmPx")
      .Cases(
          {"bpf_map_lookup_elem", "bpf_map_update_elem", "bpf_map_delete_elem"},
          "yyyyyy")
      .Default({});
}

// Keep the unique FUNC IDs from the name index. Compare the original
// types including pointer targets before erasing them for the ABI.
// No majority vote can resolve a disagreement.
struct BTFWitnesses {
  uint32_t First = 0;
  unsigned Count = 0;
  bool Conflict = false;

  void observe(const types::BTFIntegerCallIndex &Types, uint32_t ID) {
    if (!First)
      First = ID;
    else if (First == ID || !types::btfSameScalarTypes(Types, First, ID)) {
      Conflict = true;
      return;
    }
    ++Count;
  }
};

// For an unlabelled range require the entire run of checked
// branches, in order, and at least two different, unaliased globals whose
// declarations agree. Neither a partial table nor a vote by an alias can
// establish the type. Forwarders contains only name-matched direct slots.
std::optional<types::BTFScalarDefinition> linuxCFISignature(
    const BinaryImage &Image, const AArch64LinuxKernelMetadata &Kernel,
    const CFIGroup &G, llvm::ArrayRef<std::pair<va_t, va_t>> Forwarders,
    const ModuleTypes &Exports, const DefinitionIndex &Definitions,
    llvm::ArrayRef<GKIPrototype> Headers = {}) {
  auto It = llvm::lower_bound(
      Forwarders, G.Start, [](const auto &F, va_t At) { return F.first < At; });
  llvm::StringRef Type;
  std::string FirstName;
  va_t First = InvalidVA;
  bool Confirmed = false;
  const ModulePrototype *Module = nullptr;
  bool Corroborated = false, Disagree = false;
  BTFWitnesses Witnesses;
  for (va_t Slot = G.Start; Slot < G.End; Slot += G.Stride, ++It) {
    if (It == Forwarders.end() || It->first != Slot ||
        (readLE<uint32_t>(Image.readVA(Slot, 4)) == aarch64::kBTI_C) !=
            (G.Stride == 8))
      return std::nullopt;
    const va_t Body = It->second;
    const auto Pos = Definitions.ByAddress.find(Body);
    if (!Pos || Kernel.LocalTextStarts[*Pos])
      continue;
    if (Definitions.Types) {
      const auto Binding = Definitions.Entries[*Pos];
      // Only already accepted, unique global declarations can establish
      // a group. A local, weak or ambiguous spelling contributes nothing.
      if (Binding.Direct)
        Witnesses.observe(*Definitions.Types, Binding.ID);
      continue;
    }
    // A versioned export is already bound to a unique strong global.
    // Compare identities of the complete parameter and return types,
    // before lowering e.g. two distinct struct pointers to void *.
    if (auto E = Exports.find(Body); E != Exports.end()) {
      if (!Module)
        Module = &E->second;
      else if (Module == &E->second || Module->Identity != E->second.Identity)
        Disagree = true;
      else
        Corroborated = true;
    }
    const bool Conflict = Kernel.EmbeddedTextNames->anyName(
        *Pos,
        [&](llvm::StringRef Name, bool Global) {
          if (!Global)
            return false;
          auto Known = linuxCFIType(Name);
          if (!Headers.empty()) {
            if (const auto *D = findPrototype(Headers, Name);
                D && !D->RegistersOnly) {
              if (!Known.empty() && Known != D->Type)
                return true;
              Known = D->Type;
            }
          }
          if (Known.empty())
            return false;
          if (Type.empty()) {
            Type = Known;
            FirstName = Name.str();
            First = Body;
          } else if (Known != Type || Body == First || Name == FirstName)
            return true;
          else
            Confirmed = true;
          return false;
        },
        /*RequireUniqueGlobal=*/true);
    if (Conflict)
      return std::nullopt;
  }
  if (Definitions.Types) {
    if (Witnesses.Count < 2 || Witnesses.Conflict)
      return std::nullopt;
    auto D =
        types::btfScalarDefinitionByID(*Definitions.Types, Witnesses.First, 8);
    if (D)
      for (auto &P : D->Parameters)
        P.Name.clear();
    return D;
  }
  if (Confirmed)
    return cfiSignature(Type);
  if (Type.empty() && Module && Corroborated && !Disagree)
    return Module->Signature;
  return std::nullopt;
}

using ScalarDefinitions =
    decltype(AArch64LinuxKernelMetadata::ScalarDefinitions);

// Each pass looks up addresses only in its original prefix and appends
// new declarations in address order. Restore the order at the boundary.
void mergeDefinitions(ScalarDefinitions &Defs, size_t Original) {
  if (Original && Defs.size() > Original)
    std::inplace_merge(
        Defs.begin(), Defs.begin() + Original, Defs.end(),
        [](const auto &A, const auto &B) { return A.first < B.first; });
}

// Some linked kernels retain extra compatibility entry points outside
// the active dispatch tables. A name alone never establishes the frame
// convention. Require their own unique BTF definition and the same
// signed word and pt_regs pointer as an actual table implementation.
// Keep the declaration separate from membership in the dispatch table.
void bindFrameDefinitions(const BinaryImage &Image,
                          AArch64LinuxKernelMetadata &Kernel,
                          const DefinitionIndex &D,
                          llvm::ArrayRef<size_t> Candidates) {
  if (Candidates.empty())
    return;
  const auto &Types = *D.Types;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  auto Declaration =
      [&](size_t I) -> std::optional<types::BTFScalarDefinition> {
    const auto &B = D.Entries[I];
    if (!B.Global || !isSyscallWrapper(B.Name) ||
        !types::btfPointsTo(Types, B.Name, 0, types::BTFPointerTarget::Struct,
                            "pt_regs"))
      return std::nullopt;
    auto T = types::btfScalarDefinitionByID(Types, B.ID, /*RegisterCount=*/1);
    if (!T || !T->Result.Signed || T->Result.Bytes != 8 ||
        T->Parameters.size() != 1)
      return std::nullopt;
    const auto First = readLE<uint32_t>(Image.readVA(Starts[I], 4));
    if (contradictsEntryTest(Image, Kernel, I, First, 1))
      return std::nullopt;
    return T;
  };
  uint32_t Witness = 0;
  for (const auto &[Entry, ABI] : Kernel.RoutineABIs) {
    if (ABI != AArch64LinuxRoutineABI::SyscallWrapper)
      continue;
    auto Index = D.ByAddress.find(Entry);
    if (Index && Declaration(*Index)) {
      Witness = D.Entries[*Index].ID;
      break;
    }
  }
  if (!Witness)
    return;
  auto &Defs = Kernel.ScalarDefinitions;
  const size_t Known = Defs.size();
  for (size_t I : Candidates) {
    if (Kernel.RoutineABIs.contains(Starts[I]) ||
        !types::btfSameScalarTypes(Types, Witness, D.Entries[I].ID))
      continue;
    if (auto T = Declaration(I))
      Defs.emplace_back(Starts[I], std::move(*T));
  }
  mergeDefinitions(Defs, Known);
}

// Some Android 12 images keep CFI ranges but no BTF or type labels.
// Only an intact group of arm64 wrappers with independent dispatch
// witnesses can give an unlisted handler the same pt_regs declaration.
void bindCFIFrames(const BinaryImage &Image, AArch64LinuxKernelMetadata &Kernel,
                   const KernelSymbols &Symbols, const DefinitionIndex &D,
                   const EmbeddedCFIRun &CFIRun, llvm::ArrayRef<CFIGroup> Groups,
                   const llvm::DenseSet<va_t> &Syscalls,
                   llvm::function_ref<bool(va_t, size_t)> Reserved) {
  const auto Dispatched = [&](va_t PC) {
    const auto It = Kernel.RoutineABIs.find(PC);
    return It != Kernel.RoutineABIs.end() &&
           It->second == AArch64LinuxRoutineABI::SyscallWrapper;
  };
  const CFIGroup *Range = nullptr;
  for (va_t PC : Syscalls) {
    if (!Dispatched(PC))
      continue;
    const auto *G = groupAt(Groups, PC);
    if (!G)
      continue;
    if (Range && Range != G)
      return;
    Range = G;
  }
  if (!Range || Range->Signature || !Range->Constraints.empty())
    return;
  const auto &Text = *Kernel.EmbeddedTextNames;
  llvm::StringSet<> Names;
  llvm::SmallVector<va_t, 16> Pending;
  unsigned Witnesses = 0;
  for (va_t PC = Range->Start; PC < Range->End; PC += Range->Stride) {
    const auto At = D.ByAddress.find(PC);
    if (!At || !Kernel.hasEmbeddedFunctionStart(PC))
      return;
    auto Link =
        embeddedCFISlot(Image, Kernel, Symbols, D, *At, Symbols.CFIJumpTable,
                        CFIRun, readLE<uint32_t>(Image.readVA(PC, 4)));
    if (!Link || Link->Stub.Size != Range->Stride)
      return;
    llvm::StringRef Name = Link->Stub.Name;
    if (!Name.consume_back(".cfi_jt") || !isSyscallWrapper(Name) ||
        !Names.insert(Name).second)
      return;
    const va_t Body = Link->Implementation;
    const bool Table =
        Syscalls.contains(PC) && Dispatched(PC) && Dispatched(Body);
    // The range boundary may repeat the first local slot's spelling.
    // Only a checked table entry may have that repetition. It still
    // counts once and a different label makes the range ambiguous.
    if (!Text.soleLocal(*At, Link->Stub.Name) &&
        (!Table || PC != Range->Start ||
         !Text.repeatedLocal(*At, Link->Stub.Name)))
      return;
    const auto I = D.ByAddress.find(Body);
    if (!I || !Kernel.hasEmbeddedFunctionStart(Body))
      return;
    // Weak fallbacks neither establish nor receive the declaration.
    if (Text.weakDefinition(*I, Name))
      continue;
    if (!Text.anyName(*I, [&](llvm::StringRef S,
                              bool Global) { return Global && S == Name; }) ||
        contradictsEntryTest(Image, Kernel, *I,
                             readLE<uint32_t>(Image.readVA(Body, 4)), 1))
      return;
    if (Table)
      ++Witnesses;
    else if (!Reserved(Body, *I) && !Kernel.RoutineABIs.contains(PC) &&
             !Kernel.RoutineABIs.contains(Body))
      Pending.push_back(Body);
    else
      return;
  }
  if (Witnesses < 2 || Pending.empty())
    return;
  auto &Defs = Kernel.ScalarDefinitions;
  const size_t Known = Defs.size();
  const types::BTFScalarDefinition Frame{{8, true},
                                         {{{8, false, true, true}, "regs"}}};
  llvm::sort(Pending);
  size_t Next = 0;
  for (va_t Body : Pending) {
    while (Next < Known && Defs[Next].first < Body)
      ++Next;
    if (Next == Known || Defs[Next].first != Body)
      Defs.emplace_back(Body, Frame);
  }
  mergeDefinitions(Defs, Known);
}

// The checked slot, unlike a BTF name, identifies the actual code address.
// A legacy static definition from a different translation unit may share
// this spelling. Only the address-bound type can settle that conflict.
void applyCFITypes(const BinaryImage &Image, AArch64LinuxKernelMetadata &Kernel,
                   llvm::ArrayRef<CFIGroup> Groups,
                   llvm::ArrayRef<std::pair<va_t, va_t>> Forwarders,
                   const TextLabels &Labels,
                   llvm::function_ref<bool(va_t, size_t)> Reserved) {
  if (Groups.empty())
    return;
  // Map the ordered function starts to their existing text indices.
  // A slot then needs just one address lookup for its body and label.
  std::vector<uint8_t> IsFunction(Kernel.EmbeddedTextStarts.size());
  auto F = Kernel.EmbeddedFunctionStarts.begin();
  for (size_t I = 0; I < IsFunction.size(); ++I) {
    const auto PC = Kernel.EmbeddedTextStarts[I];
    while (F != Kernel.EmbeddedFunctionStarts.end() && *F < PC)
      ++F;
    IsFunction[I] = F != Kernel.EmbeddedFunctionStarts.end() && *F == PC;
  }
  std::vector<std::pair<va_t, const CFIGroup *>> Checked;
  for (const auto &[Slot, Body] : Forwarders) {
    // Group ranges are disjoint and forwarders are in slot order.
    while (!Groups.empty() && Groups.front().End <= Slot)
      Groups = Groups.drop_front();
    if (Groups.empty())
      break;
    const auto *G = &Groups.front();
    if (Slot < G->Start || (Slot - G->Start) % G->Stride || !G->Signature ||
        !G->Constraints.empty() || Kernel.RoutineABIs.contains(Body) ||
        Kernel.RoutineABIs.contains(Slot))
      continue;
    const auto Pad = readLE<uint32_t>(Image.readVA(Slot, 4)) == aarch64::kBTI_C;
    if ((Pad ? 8u : 4u) != G->Stride)
      continue;
    const auto Found = Labels.find(Body);
    if (!Found || !IsFunction[*Found] || Reserved(Body, *Found))
      continue;
    const size_t Index = *Found;
    std::string Spelling;
    // A sole local text label cannot have a competing spelling.
    if (!Kernel.LocalTextStarts[Index] &&
        Kernel.EmbeddedTextNames->anyName(Index,
                                          [&](llvm::StringRef Name, bool) {
                                            Name = unhashedName(Name, '.');
                                            if (Spelling.empty())
                                              Spelling = Name.str();
                                            return Name != Spelling;
                                          }))
      continue;
    if (!contradictsEntryTest(Image, Kernel, Index,
                              readLE<uint32_t>(Image.readVA(Body, 4)),
                              G->Signature->Parameters.size()))
      Checked.emplace_back(Body, G);
  }
  llvm::sort(Checked);
  auto &Defs = Kernel.ScalarDefinitions;
  const size_t Original = Defs.size();
  // Both sequences are ordered. Use an offset because appending a
  // missing declaration can invalidate iterators.
  size_t Next = 0;
  for (size_t I = 0; I < Checked.size(); ++I) {
    const auto [Entry, G] = Checked[I];
    if ((I && Checked[I - 1].first == Entry) ||
        (I + 1 < Checked.size() && Checked[I + 1].first == Entry))
      continue;
    while (Next < Original && Defs[Next].first < Entry)
      ++Next;
    // Keep the BTF parameter names when there is an existing declaration.
    if (Next == Original || Defs[Next].first != Entry)
      Defs.emplace_back(Entry, *G->Signature);
    else if (G->Signature->Parameters.empty())
      Defs[Next].second = *G->Signature;
  }
  mergeDefinitions(Defs, Original);
}

bool sameCarrier(types::BTFScalar X, types::BTFScalar Y) {
  return X.Bytes == Y.Bytes && X.Signed == Y.Signed && X.Pointer == Y.Pointer;
}

bool sameScalarSignature(const types::BTFScalarDefinition &A,
                         const types::BTFScalarDefinition &B,
                         bool CheckedEnumResult = false) {
  return (CheckedEnumResult || sameCarrier(A.Result, B.Result)) &&
         std::equal(A.Parameters.begin(), A.Parameters.end(),
                    B.Parameters.begin(), B.Parameters.end(),
                    [&](const auto &X, const auto &Y) {
                      return sameCarrier(X.Type, Y.Type);
                    });
}

#if defined(NEVERD_ANDROID12_GKI_BUILD)
bool matchesSourceType(llvm::StringRef Encoding,
                       const types::BTFScalarDefinition &Known) {
  const auto Type = cfiRegisters(Encoding);
  if (!Type || !sameCarrier(Type->Result, Known.Result) ||
      Type->Count != Known.Parameters.size())
    return false;
  for (unsigned I = 0; I != Type->Count; ++I)
    if (!sameCarrier(Type->Arguments[I], Known.Parameters[I].Type))
      return false;
  return true;
}
#endif

// A static BTF spelling alone is not an address. For a complete CFI
// range, cross-check each local against two other sized definitions
// reached through distinct, name-matched slots. A global can count only
// if accepted directly before range inference. This proof applies only
// to those definitions. Never spread the inferred type or argument names
// to a neighbour without its own evidence.
void bindLocalCFITypes(const BinaryImage &Image,
                       AArch64LinuxKernelMetadata &Kernel,
                       llvm::ArrayRef<CFIGroup> Groups,
                       llvm::ArrayRef<std::pair<va_t, va_t>> Forwarders,
                       const DefinitionIndex &Definitions,
                       llvm::ArrayRef<Symbol> Recovered) {
  if (Groups.empty() || !Definitions.Types)
    return;
  auto &Defs = Kernel.ScalarDefinitions;
  const size_t Known = Defs.size();
  const auto &Types = *Definitions.Types;
  // Index just the ordered prefix of recovered text, retaining the
  // first matching definition at each address.
  std::vector<size_t> ByText(Kernel.EmbeddedTextStarts.size(),
                             Recovered.size());
  size_t R = 0;
  for (size_t I = 0; I < ByText.size(); ++I) {
    const auto Entry = Kernel.EmbeddedTextStarts[I];
    while (R < Recovered.size() && Recovered[R].Addr < Entry)
      ++R;
    if (R < Recovered.size() && Recovered[R].Addr == Entry)
      ByText[I] = R;
  }
  // A body shared by multiple slots is not an independent witness.
  llvm::DenseSet<va_t> Seen, Shared;
  Seen.reserve(Forwarders.size());
  for (auto [Slot, Body] : Forwarders)
    if (!Seen.insert(Body).second)
      Shared.insert(Body);
  auto It = Forwarders.begin();
  for (const auto &G : Groups) {
    // A slot contributes at most one independent definition.
    if (G.End - G.Start < 3 * G.Stride)
      continue;
    while (It != Forwarders.end() && It->first < G.Start)
      ++It;
    const size_t Before = Defs.size();
    BTFWitnesses Locals, Globals;
    unsigned DirectGlobals = 0;
    for (va_t Slot = G.Start; Slot < G.End; Slot += G.Stride, ++It) {
      if (It == Forwarders.end() || It->first != Slot ||
          (readLE<uint32_t>(Image.readVA(Slot, 4)) == aarch64::kBTI_C) !=
              (G.Stride == 8) ||
          Shared.contains(It->second)) {
        Locals.Conflict = true;
        break;
      }
      const va_t Body = It->second;
      const auto Pos = Definitions.ByAddress.find(Body);
      if (!Pos)
        continue;
      const auto Binding = Definitions.Entries[*Pos];
      const auto Name = Binding.Name;
      if (Name.empty() || isSyscallWrapper(Name) ||
          Kernel.RoutineABIs.contains(Body) ||
          Kernel.RoutineABIs.contains(Slot))
        continue;
      const auto At = ByText[*Pos];
      const bool Sized = At != Recovered.size() && Recovered[At].Size &&
                         Recovered[At].Name == Name;
      if (Binding.Global) {
        if (!G.Constraints.matches(Types, Name)) {
          Globals.Conflict = true;
          break;
        }
        // Every disagreement vetoes the range, including one from
        // a global that cannot be used as an independent witness.
        Globals.observe(Types, Binding.ID);
        if (Sized && Binding.Direct)
          ++DirectGlobals;
        continue;
      }
      if (!Sized || Name.find_first_of(".$") != llvm::StringRef::npos ||
          (!Kernel.LocalTextStarts[*Pos] &&
           !Kernel.EmbeddedTextNames->localDefinition(*Pos, Name)))
        continue;
      auto D = types::btfScalarDefinitionByID(Types, Binding.ID, 8,
                                              /*RequireStatic=*/true);
      if (!D)
        continue;
      if (contradictsEntryTest(Image, Kernel, *Pos,
                               readLE<uint32_t>(Image.readVA(Body, 4)),
                               D->Parameters.size())) {
        Locals.Conflict = true;
        break;
      }
      if (!G.Constraints.matches(Types, Name)) {
        Locals.Conflict = true;
        break;
      }
      Locals.observe(Types, Binding.ID);
      if (Locals.Conflict)
        break;
      Defs.emplace_back(Body, std::move(*D));
    }
    if (!Locals.Count || Locals.Conflict || Locals.Count + DirectGlobals < 3 ||
        Globals.Conflict ||
        (Globals.Count &&
         !types::btfSameScalarTypes(Types, Globals.First, Locals.First))) {
      Defs.resize(Before);
      continue;
    }
    if (!G.Signature)
      continue;
    // Existing CFI declarations are authoritative. Only add the static
    // parameter names when all register types match exactly.
    if (!sameScalarSignature(Defs[Before].second, *G.Signature,
                             !G.Constraints.EnumResult.empty()))
      Defs.resize(Before);
  }
  std::sort(Defs.begin() + Known, Defs.end(),
            [](const auto &A, const auto &B) { return A.first < B.first; });
  size_t Next = 0, Out = Known;
  for (size_t I = Known; I < Defs.size(); ++I) {
    while (Next < Known && Defs[Next].first < Defs[I].first)
      ++Next;
    if (Next == Known || Defs[Next].first != Defs[I].first) {
      if (Out != I)
        Defs[Out] = std::move(Defs[I]);
      ++Out;
      continue;
    }
    // Only an unnamed declaration produced by the checked range can
    // acquire names. Preserve all other earlier declarations.
    auto &Prior = Defs[Next].second;
    if (!Prior.Parameters.empty() && Prior.Parameters.front().Name.empty())
      Prior = std::move(Defs[I].second);
  }
  Defs.resize(Out);
  mergeDefinitions(Defs, Known);
}

// Clang's arm64 KCFI check loads the type word at [target, #-4].
// Require the matching comparison, success edge, failure BRK (including
// both encoded registers) and transfer through the very same register.
std::optional<uint32_t> checkedTypeID(const uint8_t *Code) {
  if (readLE<uint32_t>(Code + 12) != KCFICompare ||
      readLE<uint32_t>(Code + 16) != 0x54000040) // b.eq .+8
    return std::nullopt;
  const auto Load = readLE<uint32_t>(Code);
  const auto Low = readLE<uint32_t>(Code + 4);
  const auto High = readLE<uint32_t>(Code + 8);
  const auto Reg = Load & 0x3e0;
  if ((Load & ~0x3e0u) != 0xb85fc010 || // ldur w16, [xN, #-4]
      Reg == 16 << 5 || Reg == 17 << 5 || Reg == 31 << 5 ||
      (Low & 0xffe0001f) != 0x72800011 ||  // movk w17, #lo
      (High & 0xffe0001f) != 0x72a00011 || // movk w17, #hi, lsl #16
      readLE<uint32_t>(Code + 20) != (0xd4304400 | Reg) ||
      (readLE<uint32_t>(Code + 24) & ~0x200000u) !=
          (branch::A64BranchRegister.Match | Reg)) // br or blr xN
    return std::nullopt;
  return ((High >> 5 & 0xffff) << 16) | (Low >> 5 & 0xffff);
}

// Store 32-bit identifiers in a wider key so all bit patterns are usable.
llvm::DenseSet<uint64_t> checkedTypeIDs(const BinaryImage &Image) {
  llvm::DenseSet<uint64_t> IDs;
  for (const auto &Seg : Image.Segments) {
    if (!Seg.isExecutable() || Seg.VA % 4)
      continue;
    const auto Size = std::min<uint64_t>(Seg.FileSz, Seg.Data.size());
    if (Size < 28)
      continue;
    // The comparison is the fourth word. Search only positions with
    // three complete words on either side, then verify the full check.
    visitKCFIComparisons(
        {Seg.Data.data() + 12, size_t(Size - 24)}, [&](size_t Offset) {
          if (auto ID = checkedTypeID(Seg.Data.data() + Offset))
            IDs.insert(*ID);
        });
  }
  return IDs;
}

struct ExtentEvidence {
  const BinaryImage &Image;
  const AArch64LinuxKernelMetadata &Kernel;
  llvm::DenseSet<uint64_t> IDs;
  llvm::DenseSet<va_t> NoReturn;

  // Most direct calls reach neither a nonreturning routine nor a
  // candidate local. A compact filter can rule out both lookups. Hits
  // still need an exact address in the corresponding table.
  enum : uint8_t { MayStop = 1, MayName = 2, MayLocal = 4 };
  std::vector<uint8_t> CallHints;

  size_t bucket(va_t PC) const { return (PC >> 2) & (CallHints.size() - 1); }

  void indexCalls(const LocalCopies &Copies, const DefinitionIndex &D) {
    const size_t Count =
        size_t(NoReturn.size()) + Copies.Names.size() + D.Entries.size() / 4;
    CallHints.resize(std::bit_ceil(4 * Count));
    for (va_t PC : NoReturn)
      CallHints[bucket(PC)] |= MayStop;
    for (const auto &Item : Copies.Names)
      CallHints[bucket(Item.first)] |= MayName;
    for (size_t I = 0; I != D.Entries.size(); ++I)
      if (!D.Entries[I].Name.empty() && Kernel.LocalTextStarts[I])
        CallHints[bucket(Kernel.EmbeddedTextStarts[I])] |= MayLocal;
  }

  // A selector may jump or fall through, irrespective of the bytes
  // installed at boot. InvalidVA rules out a proof through that site.
  struct Selector {
    va_t Site, Target;
  };
  using Sites = llvm::ArrayRef<Selector>;
  struct Interval {
    Sites Patches;
    llvm::ArrayRef<std::pair<va_t, va_t>> Storage;

    // The labels are ordered and never inside replacement storage.
    // Partition both sorted inputs at each label, even a rejected one.
    Interval takeBefore(va_t Entry) {
      Interval Prefix{
          Patches.take_while([&](const auto &P) { return P.Site < Entry; }),
          Storage.take_while([&](const auto &R) { return R.first < Entry; })};
      Patches = Patches.drop_front(Prefix.Patches.size());
      Storage = Storage.drop_front(Prefix.Storage.size());
      return Prefix;
    }

    bool stores(va_t PC) const {
      return llvm::any_of(Storage, [&](const auto &Range) {
        return PC >= Range.first && PC < Range.second;
      });
    }
  };
  std::vector<Selector> Selectors;
  llvm::DenseSet<va_t> RuntimeTargets;

  llvm::ArrayRef<std::pair<va_t, va_t>> Unresolved, GapData, ArgumentData;
  llvm::ArrayRef<std::pair<va_t, va_t>> Frames;
  ExtentEvidence(const BinaryImage &Image,
                 const AArch64LinuxKernelMetadata &Kernel,
                 const AlternativeExclusions &Excluded,
                 llvm::ArrayRef<std::pair<va_t, va_t>> Frames)
      : Image(Image), Kernel(Kernel), Unresolved(Excluded.Control),
        GapData(Excluded.GapData), ArgumentData(Excluded.ArgumentData),
        Frames(Frames) {
    for (const auto &[Entry, ABI] : Kernel.RoutineABIs)
      if (aarch64LinuxNoReturnRoutine(ABI))
        NoReturn.insert(Entry);
    // Both inputs are in patch-site order. Merge them once so proving
    // contiguous bodies can advance through the sites in address order.
    Selectors.reserve(Kernel.Alternatives.size() + Kernel.JumpLabels.size());
    const auto append = [&](va_t Site, va_t Target) {
      if (Selectors.empty() || Selectors.back().Site != Site)
        Selectors.push_back({Site, Target});
      else if (Selectors.back().Target != Target)
        Selectors.back().Target = InvalidVA;
      if (Target != InvalidVA)
        RuntimeTargets.insert(Target);
    };
    auto Jumps = llvm::ArrayRef(Kernel.JumpLabels);
    const auto add = [&](va_t Site, va_t Target) {
      while (!Jumps.empty() && Jumps.front().Site <= Site) {
        append(Jumps.front().Site, Jumps.front().Target);
        Jumps = Jumps.drop_front();
      }
      append(Site, Target);
    };
    for (const auto &Alt : Kernel.Alternatives) {
      if (Alt.Size == 4 && !Alt.ReplacementNops &&
          Alt.DirectTarget == InvalidVA) {
        const auto Calls = Kernel.replacementTransfersAt(Alt.Site);
        const auto *Original = fileBytes(Image, Alt.Site, 4, true);
        if (Original && readLE<uint32_t>(Original) == aarch64::kNop &&
            Calls.size() == 1 && Calls.front().IsCall &&
            Kernel.hasEmbeddedTextStart(Calls.front().Target)) {
          // The NOP reaches the next word. A direct call to a known
          // entry can return there as well. Its target remains reserved.
          // Do not treat this optional call as proof of a caller ABI.
          add(Alt.Site, Alt.continuation());
          continue;
        }
      }
      if (Alt.LinearReplacement) {
        // The default path still has to account for all stored words,
        // including branches inside an atomic loop. The other path
        // reaches the continuation, without decoding replacement storage.
        add(Alt.Site, Alt.continuation());
        for (va_t At = Alt.Site + 4; At < Alt.continuation(); At += 4)
          RuntimeTargets.insert(At);
        continue;
      }
      va_t Target = Alt.DirectTarget;
      if (Target == InvalidVA && Alt.Size == 4 && Alt.ReplacementNops)
        if (const auto *Bytes = fileBytes(Image, Alt.Site, 4, true)) {
          const auto Original = readLE<uint32_t>(Bytes);
          const bool Call = branch::A64BranchOrLink.matches(Original) &&
                            !branch::A64Branch.matches(Original);
          const bool Break = (Original & 0xffe0001fu) == 0xd4200000u;
          if (Call || Break || Original == 0xd65f03c0u)
            Target = Alt.continuation();
        }
      for (va_t Site = Alt.Site; Site < Alt.continuation(); Site += 4)
        add(Site, Target);
    }
    for (const auto &Jump : Jumps)
      append(Jump.Site, Jump.Target);
    for (const auto &Transfer : Kernel.ReplacementTransfers)
      RuntimeTargets.insert(Transfer.Target);
  }

  // A failed walk can disprove a label span without invalidating an
  // independently bounded function. Never create an entry or extend a
  // symbol from unwind data here. Replacement storage contradicts even
  // a matching FDE; a selector or an unresolved edge does not.
  void discardLabelSpan(Symbol &S) const {
    const va_t End = S.Addr + S.Size;
    if (!llvm::binary_search(Frames, std::pair{S.Addr, End}) ||
        hasPatch(Kernel.ReplacementRanges, S.Addr, End))
      S.Size = 0;
  }

  bool reserved(va_t PC, const Interval &Region) const {
    return RuntimeTargets.contains(PC) || Region.stores(PC);
  }

  bool stops(uint32_t Word, va_t Site) const {
    if (Word == 0xd65f03c0) // ret x30
      return true;
    if (branch::A64BranchLink.matches(Word)) {
      const auto Target = branch::a64BranchTarget(Word, Site);
      return Target && NoReturn.contains(*Target);
    }
    return Word == kAArch64LinuxBugWord && Kernel.isFatalBugAt(Site, Image);
  }
};

bool isCheckTrap(uint32_t Word) { return (Word & ~0x3e0u) == 0xd4304400; }

// At an independently established definition, a terminal BRK can close
// the previous extent. Keep the same resume policy as the decoder. An
// inline type check must instead reach its own register transfer.
bool endsBeforeDefinition(uint32_t Word) {
  return (Word & 0xffe0001fu) == 0xd4200000u && !isCheckTrap(Word) &&
         !isAArch64ResumableBreakCode((Word >> 5) & 0xffff);
}

// Accept a checked identifier as an entry preamble only when the
// preceding text cannot fall through to it. Do not read across an
// intervening object, mapping boundary or alternative replacement.
bool hasTypePreamble(const ExtentEvidence &E, size_t Index,
                     const ExtentEvidence::Interval &Region) {
  if (E.IDs.empty() || !Index)
    return false;
  const auto &Starts = E.Kernel.EmbeddedTextStarts;
  const va_t Entry = Starts[Index];
  const auto Begin = Starts[Index - 1];
  if (Entry - Begin < 8 ||
      E.Kernel.EmbeddedTextNames->limit(Index - 1) != Entry)
    return false;
  const auto *Body = fileBytes(E.Image, Begin, Entry - Begin + 4, true);
  if (!Body || !E.IDs.contains(readLE<uint32_t>(Body + (Entry - Begin - 4))) ||
      (!Region.Patches.empty() && Region.Patches.back().Site >= Entry - 8) ||
      E.reserved(Entry - 4, Region) || Region.stores(Entry - 8))
    return false;
  const auto Prev = readLE<uint32_t>(Body + (Entry - Begin - 8));
  if (!E.stops(Prev, Entry - 8) && !endsBeforeDefinition(Prev) &&
      !branch::A64BranchRegister.matches(Prev) &&
      !branch::A64Branch.matches(Prev))
    return false;
  for (va_t PC = Begin; PC < Entry - 4; PC += 4) {
    const auto Word = readLE<uint32_t>(Body + (PC - Begin));
    // All immediate branch offsets count words. Their low bits must
    // match the distance to the preamble even before sign extension.
    // A match still needs the full opcode and signed displacement.
    constexpr auto Test = branch::A64TestBranchOffset;
    constexpr BitField Direct{branch::A64BranchOffset.Low, Test.Width};
    static_assert(branch::A64ConditionalBranchOffset.Low == Test.Low &&
                  branch::A64ConditionalBranchOffset.Width >= Test.Width &&
                  branch::A64BranchOffset.Width >= Test.Width);
    const auto Low = ((Entry - 4 - PC) / branch::A64InstructionBytes) &
                     llvm::maskTrailingOnes<uint32_t>(Test.Width);
    // A short compare supplies fewer bits than either field.
    if (Direct.extract(Word) != Low && Test.extract(Word) != Low &&
        !ShortCompareGroup.matches(Word))
      continue;
    const auto Delta = branch::A64BranchOrLink.matches(Word)
                           ? std::optional(branch::a64BranchDisplacement(Word))
                           : kernelConditionalDisplacement(Word);
    if (Delta && PC + *Delta == Entry - 4)
      return false;
  }
  return true;
}

// A word outside a closed body can have the top bits of B or BL. Keep
// every plausible transfer. In a linked Image with no fixup at this site,
// an immediate destination outside all mapped segments cannot name an
// instruction of the image. No condition or indirect target is assumed.
bool unmappedTransfer(const BinaryImage &Image, va_t Site, uint32_t Word) {
  if (!branch::A64BranchOrLink.matches(Word) || Image.IsRelocatable ||
      Image.hasUnappliedCodeRelocation(Site, 4))
    return false;
  const auto Target = branch::a64BranchTarget(Word, Site);
  return !Target || !Image.getSegmentFor(*Target);
}

// This decoder belongs to one image and operates in a single AArch64
// mode. Allocate its instruction and detail storage only on first use.
class RegisterDecoder {
  csh Handle = 0;
  cs_insn *Insn = nullptr;

public:
  RegisterDecoder() = default;
  RegisterDecoder(const RegisterDecoder &) = delete;
  RegisterDecoder &operator=(const RegisterDecoder &) = delete;
  ~RegisterDecoder() {
    if (Insn)
      cs_free(Insn, 1);
    if (Handle)
      cs_close(&Handle);
  }

  template <class Visitor>
  bool visit(const uint8_t *Bytes, va_t PC, size_t Left, Visitor Visit) {
    if (!Handle) {
      if (cs_open(CS_ARCH_AARCH64, CS_MODE_ARM, &Handle) != CS_ERR_OK ||
          cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
        return false;
      Insn = cs_malloc(Handle);
    }
    if (!Insn)
      return false;
    while (Left) {
      const auto Word = readLE<uint32_t>(Bytes);
      if (!cs_disasm_iter(Handle, &Bytes, &Left, &PC, Insn) ||
          Insn->size != 4 || Insn->id == AARCH64_INS_BRK)
        return false;
      cs_regs Reads, Writes;
      uint8_t NR = 0, NW = 0;
      if (cs_regs_access(Handle, Insn, Reads, &NR, Writes, &NW) != CS_ERR_OK)
        return false;
      if (!Visit(Word, Insn, llvm::ArrayRef(Reads, NR),
                 llvm::ArrayRef(Writes, NW)))
        return false;
    }
    return true;
  }
};

template <class Visitor>
bool visitRegisters(const uint8_t *Bytes, va_t PC, size_t Left, Visitor Visit) {
  return RegisterDecoder().visit(Bytes, PC, Left, Visit);
}

bool dataPatchIn(llvm::ArrayRef<std::pair<va_t, va_t>> Patches, va_t Begin,
                 va_t End) {
  const auto It = llvm::lower_bound(
      Patches, Begin, [](const auto &R, va_t PC) { return R.second <= PC; });
  return It != Patches.end() && It->first < End;
}

struct TableExtent {
  // One lazy decoder per image walk. Each query still checks the
  // actual words, addresses and write sets for that dispatch.
  RegisterDecoder Decoder;
  llvm::ArrayRef<std::pair<va_t, va_t>> Patches;
  llvm::SmallVector<std::pair<uint64_t, uint64_t>, 2> Guards;
  llvm::SmallVector<uint64_t, 16> Targets;
  llvm::SmallVector<uint64_t, 2> Markers;
  llvm::SmallVector<uint64_t, 2> SelectorTargets;
  uint64_t Size = 0;

  explicit TableExtent(llvm::ArrayRef<std::pair<va_t, va_t>> Patches)
      : Patches(Patches) {}

  void clear() {
    Guards.clear();
    Targets.clear();
    Markers.clear();
    SelectorTargets.clear();
    Size = 0;
  }

  // Every word has been visited. Reuse those marks for the interiors of
  // all guarded sequences. No edge (including one from another switch)
  // may skip the index definition or range check. Scan the body once.
  bool guarded(const uint8_t *Body, llvm::MutableArrayRef<uint8_t> Marks) {
    std::fill(Marks.begin(), Marks.end(), 0);
    for (const auto &[Begin, Last] : Guards)
      std::fill(Marks.begin() + Begin / 4 + 1, Marks.begin() + Last / 4 + 1, 1);
    for (auto Target : Targets)
      if (Marks[Target / 4])
        return false;
    // A boot-time selector is an edge the bytes do not show. Apply the
    // same rule as to a visible branch: control may not enter the
    // guarded sequence past its index definition or range check.
    for (auto Target : SelectorTargets)
      if (Target / 4 < Marks.size() && Marks[Target / 4])
        return false;
    for (size_t I = 0; I < Marks.size(); ++I) {
      const auto Word = readLE<uint32_t>(Body + I * 4);
      if (I && isFunctionEntryMarkerWordAArch64(Word))
        Markers.push_back(I * 4);
      if (!aarch64::isBranchOrSystem(Word))
        continue;
      auto Delta = kernelConditionalDisplacement(Word);
      if (branch::A64BranchOrLink.matches(Word))
        Delta = branch::a64BranchDisplacement(Word);
      if (Delta) {
        const uint64_t Target = uint64_t(I) + *Delta / 4;
        if (Target < Marks.size() && Marks[Target])
          return false;
      }
    }
    return true;
  }
};

// LDP can define the index in either destination. Only the non-updating
// W pair with distinct destinations can supply the zero extension.
bool narrowPair(uint32_t Word) {
  return (Word & 0xffc00000u) == 0x29400000u &&
         (Word & 31) != ((Word >> 10) & 31);
}

// A comparison of Wn cannot bound a subsequent access through Xn unless
// the reaching definition also cleared the high bits.
std::optional<uint64_t> narrowIndexDefinition(RegisterDecoder &Decoder,
                                              const uint8_t *Body, va_t Start,
                                              uint64_t Compare,
                                              unsigned Index) {
  // A forward conditional exit before the comparison preserves Wn on
  // fallthrough. TableExtent::guarded rejects any branch which could
  // bypass the defining write. Check the destination and all intervening
  // writes in full detail, even when the low bits suggest a definition.
  uint64_t Begin = Compare;
  for (;;) {
    if (!Begin)
      return std::nullopt;
    Begin -= 4;
    const auto Word = readLE<uint32_t>(Body + Begin);
    if (aarch64::isBranchOrSystem(Word)) {
      if (branch::a64ConditionalBranchDisplacement(Word).value_or(0) > 0)
        continue;
      return std::nullopt;
    }
    if ((Word & 31) == Index) {
      // An adjacent W add/sub immediate or unsigned offset integer
      // load has a single possible destination. There are no intervening
      // writes to check. All other forms still need the register masks.
      const auto Op = Word & 0xffc00000u;
      if (Begin + 4 == Compare &&
          ((Word & 0x9f800000u) == 0x11000000u || Op == 0xb9400000u ||
           Op == 0x39400000u || Op == 0x79400000u))
        return Begin;
      break;
    }
    if (narrowPair(Word) && ((Word >> 10) & 31) == Index)
      break;
  }
  const auto PC = Start + Begin;
  const auto Check = [&](uint32_t Word, const cs_insn *Insn, auto,
                         auto Writes) {
    if (llvm::is_contained(Writes, AARCH64_REG_X0 + Index)) {
      // A 64-bit mask or unsigned extraction can also clear bits
      // 32..63. The selected bits may come from either half.
      const unsigned R = (Word >> 16) & 63, S = (Word >> 10) & 63;
      const auto Op = Word & 0xffc00000u;
      return Insn->address == PC && (Word & 31) == Index &&
             ((Op == 0x92400000u && R == 0 && S < 32) ||
              (Op == 0xd3400000u && R <= S && S - R < 32));
    }
    const bool WritesW = llvm::is_contained(Writes, AARCH64_REG_W0 + Index);
    if (Insn->address != PC)
      return !WritesW;
    switch (Insn->id) {
    case AARCH64_INS_LDP:
      return WritesW && narrowPair(Word);
    case AARCH64_INS_ADD:
    case AARCH64_INS_ADDS:
    case AARCH64_INS_SUB:
    case AARCH64_INS_SUBS:
    case AARCH64_INS_ASR:
    case AARCH64_INS_SBFM:
    case AARCH64_INS_LSL:
    case AARCH64_INS_CSEL:
    case AARCH64_INS_AND:
    case AARCH64_INS_ORR:
    case AARCH64_INS_EOR:
    case AARCH64_INS_MOV:
    case AARCH64_INS_LSR:
    case AARCH64_INS_EXTR:
    case AARCH64_INS_ROR:
    case AARCH64_INS_UBFM:
    case AARCH64_INS_LDRSB:
    case AARCH64_INS_LDRSH:
    case AARCH64_INS_LDR:
    case AARCH64_INS_LDRB:
    case AARCH64_INS_LDRH:
    case AARCH64_INS_LDUR:
    case AARCH64_INS_LDURB:
    case AARCH64_INS_LDURH:
      return WritesW;
    default:
      return false;
    }
  };
  if (!Decoder.visit(Body + Begin, PC, Compare - Begin, Check))
    return std::nullopt;
  return Begin;
}

// The compiler can interleave a prologue or argument setup with the
// compare, guard and address calculation. None of these forms writes
// NZCV. A store may update only SP and no live register may change.
bool independentSetup(uint32_t Word, unsigned Live, unsigned Other = 31,
                      unsigned Source = 31) {
  const auto Preserved = [&](unsigned Dest) {
    return Dest != Live && Dest != Other && Dest != Source && Dest != 31;
  };
  if (Word == aarch64::kNop)
    return true;
  if (AArch64SignLR.matches(Word))
    return Preserved(30);
  if ((Word & 0x3fc00000u) == 0x39000000u || // STR B/H/W/X, unsigned offset
      (Word & 0x3fe00c00u) == 0x38000000u || // STUR B/H/W/X
      (Word & 0xffc00000u) == 0xa9000000u || // STP X, signed offset
      (Word & 0xffc003e0u) == 0xa98003e0u || // STP X, [SP, #off]!
      (Word & 0xffc003ffu) == 0xd10003ffu)   // SUB SP, SP, #imm
    return true;
  const auto Rd = Word & 31;
  if (!Preserved(Rd))
    return false;
  if ((Word & 0x7fc00000u) == 0x29400000u) { // LDP W/X, signed offset
    const auto Second = (Word >> 10) & 31;
    return Second != Rd && Preserved(Second);
  }
  const bool Wide = Word >> 31;
  const auto Op = Word & 0x7f800000u;
  if (Op == 0x12000000u || Op == 0x32000000u) { // AND/ORR immediate
    // Require the full register element size, excluding all ones.
    const unsigned S = (Word >> 10) & 63;
    return ((Word >> 22) & 1) == Wide && S < (Wide ? 63u : 31u);
  }
  // Bitfield operations, including immediate shifts and extensions.
  // Check N against sf and both immediate widths for the W forms.
  if (Op == 0x13000000u || Op == 0x33000000u || Op == 0x53000000u)
    return ((Word >> 22) & 1) == Wide && (Wide || !(Word & 0x00208000u));
  if (Op == 0x72800000u) // MOVK
    return Wide || !(Word & 0x00400000u);
  return (Word & 0xffc00000u) == 0xb9800000u || // LDRSW, unsigned offset
         (Word & 0x3fc00000u) == 0x39400000u || // LDR B/H/W/X
         (Word & 0xffe0fc00u) == 0xb8606800u || // LDR Wt, [Xn, Xm]
         (Word & 0x3fe00c00u) == 0x38400000u || // LDUR B/H/W/X
         (Word & 0x7fe0fc00u) == 0x0a000000u || // AND W/X, no shift
         (Word & 0x7fe0fc00u) == 0x2a000000u || // ORR or MOV, no shift
         (Word & 0xffc00000u) == 0x12800000u || // MOVN Wd
         (Word & 0xff800000u) == 0x92800000u || // MOVN Xd
         (Word & 0xff800000u) == 0xd2800000u || // MOVZ Xd
         (Word & 0xffc00000u) == 0x52800000u || // MOVZ Wd
         (Word & aarch64::kADRP_Mask) == aarch64::kADRP_Op ||
         (Word & 0x3fc00000u) == 0x11000000u || // ADD/SUB immediate
         (Word & 0x3fe0fc00u) == 0x0b000000u;   // ADD/SUB, no shift
}

struct DispatchBound {
  uint64_t Begin, PageAt;
  uint32_t Page, Low;
  unsigned Count;
};

// With no default edge the entire range must come from the index itself.
// A low mask or one unsigned extraction can supply a dense power of two.
// Find it and both parts of the table address on a single path, allowing
// the compiler to interleave the two computations in either order.
std::optional<DispatchBound> maskedDispatch(const uint8_t *Body,
                                            uint64_t BaseAt, unsigned Index,
                                            unsigned TableReg) {
  uint64_t Begin = BaseAt, PageAt = 0;
  uint32_t Low = 0, Page = 0;
  unsigned Count = 0, Address = 31, Input = 31;
  while (Begin && (!Count || !Page)) {
    Begin -= 4;
    const auto Word = readLE<uint32_t>(Body + Begin);
    if (independentSetup(Word, Index, TableReg, Address))
      continue;
    const unsigned Rd = Word & 31, Rn = (Word >> 5) & 31;
    const auto Op = Word & 0xffc00000u;
    if (!Count && Rd == Index) {
      const unsigned R = (Word >> 16) & 63, S = (Word >> 10) & 63;
      unsigned Bits;
      if (R == 0 &&
          ((Op == 0x12000000u && S < 31) || (Op == 0x92400000u && S < 63)))
        Bits = S + 1;
      else if (R <= S && ((Op == 0x53000000u && S < 32) || Op == 0xd3400000u))
        Bits = S - R + 1;
      else
        return std::nullopt;
      if (Rn == 31 || Bits >= std::bit_width(limits::kMaxJumpTableEntries))
        return std::nullopt;
      Input = Rn;
      Count = 1u << Bits;
    } else if (!Low && Rd == TableReg && Op == 0x91000000u) {
      if (Rn == 31 || Rn == Index)
        return std::nullopt;
      Low = Word;
      Address = Rn;
    } else if (Low && !Page && Rd == Address &&
               (Word & aarch64::kADRP_Mask) == aarch64::kADRP_Op) {
      PageAt = Begin;
      Page = Word;
    } else {
      return std::nullopt;
    }
  }
  if (!Page || !Count || Input == Address || Input == TableReg)
    return std::nullopt;
  return DispatchBound{Begin, PageAt, Page, Low, Count};
}

std::optional<DispatchBound> comparedDispatch(RegisterDecoder &Decoder,
                                              const uint8_t *Body, va_t Start,
                                              uint64_t BaseAt, unsigned Index,
                                              unsigned TableReg,
                                              uint32_t Load) {
  if (BaseAt < 16)
    return std::nullopt;
  const auto At = [&](uint64_t From) { return readLE<uint32_t>(Body + From); };
  // The checked index may be copied or recomputed on either side
  // of the table address calculation. Track the source of one such
  // write, including across the ADRP and ADD themselves.
  unsigned Checked = Index, Source = 31;
  uint32_t Field = 0;
  bool Defined = false;
  const auto Setup = [&](uint32_t Word, unsigned Address = 31) {
    if (Defined || (Word & 31) != Index || Index == Address)
      return independentSetup(Word, Checked, Address, Source);
    if ((Word & 0xffe0ffe0u) == 0x2a0003e0u) { // MOV Windex, Wm
      Checked = (Word >> 16) & 31;
      if (Checked == 31)
        return false;
    } else {
      // AND with a low contiguous mask or UBFM extracting bits
      // entirely from the low word. Require the identical W operation
      // before the check, using a distinct, unchanged input.
      const unsigned R = (Word >> 16) & 63, S = (Word >> 10) & 63;
      const auto Op = Word & 0xffc00000u;
      if (!((Op == 0x92400000u && R == 0 && S < 31) ||
            (Op == 0xd3400000u && R <= S && S < 32)))
        return independentSetup(Word, Checked, Address, Source);
      Source = (Word >> 5) & 31;
      if (Source == 31 || Source == Index)
        return false;
      Field = Word & ~0x80400000u; // clear sf and N
    }
    Defined = true;
    return true;
  };
  uint64_t LowAt = BaseAt - 4;
  while (LowAt > 12 && Setup(At(LowAt), TableReg))
    LowAt -= 4;
  const auto Low = At(LowAt);
  if ((Low & 0xffc00000) != 0x91000000 || TableReg == Checked ||
      TableReg == Source)
    return std::nullopt;
  uint64_t PageAt = LowAt - 4;
  while (PageAt > 8 && Setup(At(PageAt), (Low >> 5) & 31))
    PageAt -= 4;
  const auto Page = At(PageAt);
  if ((Page & aarch64::kADRP_Mask) != aarch64::kADRP_Op ||
      (Page & 31) == Checked || (Page & 31) == Source)
    return std::nullopt;
  uint64_t GuardAt = PageAt - 4;
  while (GuardAt > 4 && Setup(At(GuardAt)))
    GuardAt -= 4;
  const auto Guard = At(GuardAt);
  if ((Guard & 0xff00001f) != 0x54000008 && (Guard & 0xff00001f) != 0x54000002)
    return std::nullopt;
  uint64_t CompareAt = GuardAt - 4;
  while (CompareAt && independentSetup(At(CompareAt), Checked, Source))
    CompareAt -= 4;
  const auto Compare = At(CompareAt);
  if ((Compare & 0x7fc003ff) != (0x7100001f | (Checked << 5)))
    return std::nullopt;
  const unsigned Count = ((Compare >> 10) & 4095) + ((Guard & 15) == 8);
  uint64_t Begin = CompareAt;
  if (Field) {
    while (Begin && independentSetup(At(Begin - 4), Index, Source))
      Begin -= 4;
    if (!Begin || At(Begin - 4) != Field)
      return std::nullopt;
    Begin -= 4;
  } else if (!Defined && !(Compare >> 31) && (Load & 0x2000)) {
    const auto Def = narrowIndexDefinition(Decoder, Body, Start, Begin, Index);
    if (!Def)
      return std::nullopt;
    Begin = *Def;
  }
  return DispatchBound{Begin, PageAt, Page, Low, Count};
}

// Check a local switch only for sizing and interior prologue markers.
// No CFG edges, types or indirect call targets escape this walk.
bool localDispatch(const ExtentEvidence &E, TableExtent &Table,
                   ExtentEvidence::Sites Sites, const uint8_t *Body, va_t Start,
                   uint64_t Size, uint64_t Offset,
                   llvm::function_ref<bool(uint64_t)> Queue) {
  if (Offset < 24 || E.Image.IsRelocatable)
    return false;
  const auto At = [&](uint64_t From) { return readLE<uint32_t>(Body + From); };
  // Both proofs end in ADR, indexed load, ADD and BR.
  const auto Jump = At(Offset);
  const auto JumpReg = (Jump >> 5) & 31;
  uint64_t SumAt = Offset - 4;
  while (SumAt > 20 && independentSetup(At(SumAt), JumpReg))
    SumAt -= 4;
  const auto BaseAt = SumAt - 8;
  const auto Base = At(BaseAt), Load = At(SumAt - 4), Add = At(SumAt);
  const unsigned Index = (Load >> 16) & 31;
  const unsigned TableReg = (Load >> 5) & 31;
  if (Index == 31 || TableReg == 31 || TableReg == Index ||
      (Base & aarch64::kADRP_Mask) != aarch64::kADR_Op)
    return false;
  unsigned Width;
  switch (Load & 0xffe0fc00) {
  case 0x38606800: // ldrb Wt, [Xb, Xn]
  case 0x38604800: // ldrb Wt, [Xb, Wn, uxtw]
    Width = 1;
    break;
  case 0x78607800: // ldrh with scale 2
  case 0x78605800:
    Width = 2;
    break;
  case 0xb8a07800: // ldrsw with scale 4
  case 0xb8a05800:
    Width = 4;
    break;
  default:
    return false;
  }
  auto Bound = comparedDispatch(Table.Decoder, Body, Start, BaseAt, Index,
                                TableReg, Load);
  if (!Bound)
    Bound = maskedDispatch(Body, BaseAt, Index, TableReg);
  if (!Bound)
    return false;
  const auto [Begin, PageAt, Page, Low, Count] = *Bound;
  if (Count < limits::kMinJumpTableEntries ||
      Count > limits::kMaxJumpTableEntries - Table.Targets.size())
    return false;
  const unsigned PageReg = Page & 31, Anchor = Base & 31, Temp = Load & 31,
                 Result = Add & 31;
  const auto Sum = Width == 4 ? 0x8b000000u : 0x8b000800u;
  if (PageReg == 31 || Anchor == 31 || Temp == 31 || Result == 31 ||
      PageReg == Index || Anchor == Index || Anchor == TableReg ||
      Anchor == Temp || ((Low >> 5) & 31) != PageReg ||
      (Low & 31) != TableReg ||
      Add != (Sum | (Temp << 16) | (Anchor << 5) | Result) || JumpReg != Result)
    return false;
  const auto PC = Start + Offset;
  const auto [RO, End] = E.Kernel.ReadOnlyData;
  const auto Preferred = E.Kernel.LinkedTextBase.value_or(E.Image.Base);
  const auto Slide = E.Image.Base - Preferred;
  const auto High =
      aarch64::decodePCRelativeAddress(Page, Start + PageAt - Slide);
  const auto Origin = aarch64::decodePCRelativeAddress(Base, Start + BaseAt);
  if (!High || !Origin)
    return false;
  const auto Address = *High + Slide + ((Low >> 10) & 4095);
  const uint64_t Length = Count * Width;
  if (Address < RO || Address >= End || Length > End - Address ||
      (Address - Slide) % Width ||
      (Address < Start + Size && Start < Address + Length) ||
      E.Image.hasUnappliedCodeRelocation(Start, Size) ||
      E.Image.hasUnappliedCodeRelocation(Address, Length) ||
      // An unresolved transfer anywhere could skip the guard. A
      // straight-line patch is relevant only in the dispatch itself
      // (including the reaching index definition) or in the table.
      dataPatchIn(E.Unresolved, Start, Start + Size) ||
      dataPatchIn(Table.Patches, Start + Begin, PC + 4) ||
      dataPatchIn(Table.Patches, Address, Address + Length) ||
      dataPatchIn(E.Kernel.ReplacementRanges, Address, Address + Length))
    return false;
  const auto *Data = fileBytes(E.Image, Address, Length);
  if (!Data)
    return false;
  const auto Site = llvm::lower_bound(
      Sites, Start + Begin, [](const auto &P, va_t At) { return P.Site < At; });
  if (Site != Sites.end() && Site->Site <= PC)
    return false;
  for (uint64_t I = Begin; I <= Offset; I += 4)
    if (E.RuntimeTargets.contains(Start + I) ||
        E.Image.DataInCode.contains(Start + I))
      return false;
  Table.Guards.emplace_back(Begin, Offset);
  for (const auto &P : Sites)
    if (P.Target != InvalidVA && P.Target >= Start && P.Target < Start + Size)
      Table.SelectorTargets.push_back(P.Target - Start);
  bool Distinct = false;
  uint64_t First = 0;
  for (unsigned I = 0; I < Count; ++I) {
    const auto *Bytes = Data + I * Width;
    const int64_t Delta =
        Width == 4 ? int64_t(readLE<int32_t>(Bytes))
                   : 4 * (Width == 2 ? readLE<uint16_t>(Bytes) : Bytes[0]);
    const auto Target = *Origin + Delta - Start;
    if (!Queue(Target))
      return false;
    Table.Targets.push_back(Target);
    if (I == 0)
      First = Target;
    else
      Distinct |= First != Target;
  }
  return Distinct;
}

bool markedDataIn(const BinaryImage &Image, va_t Start, va_t End) {
  const auto It = Image.DataInCode.lower_bound(Start);
  return It != Image.DataInCode.end() && *It < End;
}

struct ColdExtent {
  va_t Start;
  const uint8_t *Body;
  uint64_t Size;
};

enum class ExtentEnd {
  Fixed,
  Fallback,
  Label,
  Definition,
  Preamble,
  GuardedTrap,
  CheckedTail
};

// The main walk visits adjacent bodies one at a time. Reuse its
// storage. Independent checks get a separate, empty set of names.
struct DirectSite {
  size_t Offset;
  va_t Target;
};

struct ExtentWalk {
  LocalCopies Copies;
  // Only a complete, closed walk provides direct calls to naming
  // and translation-unit checks. Clear Direct before recording a body.
  bool Record = false;
  llvm::SmallVector<DirectSite, 4> Direct;
  llvm::SmallVector<uint8_t, 64> State;
  llvm::SmallVector<uint64_t, 8> Pending;
  llvm::SmallVector<va_t, 2> Called;
};

enum class ExtentLayout { Plain, Patched, Split };

// Walk from the entry, including both successors of a conditional jump.
// A backward edge can account for a skipped block, but a cycle alone
// cannot establish ownership. Reject gaps, unresolved exits and escaping
// jumps. The decoder still owns instruction validity and detailed flow.
template <ExtentLayout Layout>
void walkExtent(const ExtentEvidence &E, const ExtentEvidence::Interval &Region,
                Symbol &S, va_t Limit, ExtentEnd Boundary,
                bool PreviouslyPublished, ExtentWalk &Walk, TableExtent *Table,
                const ColdExtent *Cold, bool AllowZeroFiller = false) {
  auto &Copies = Walk.Copies;
  const auto Span = Limit - S.Addr;
  // A previously published extent already stops at contiguous replacement
  // storage. Compare it with the owned prefix, not the next text label.
  auto OwnedSpan = Span;
  if (!Region.Storage.empty()) {
    const auto [Begin, End] = Region.Storage.front();
    if (Region.Storage.size() == 1 && Begin > S.Addr && End == Limit)
      OwnedSpan = Begin - S.Addr;
  }
  if ((PreviouslyPublished && S.Size != OwnedSpan) || Span < 4 || Span % 4)
    return;
  if (dataPatchIn(E.Unresolved, S.Addr, Limit)) {
    if (PreviouslyPublished)
      E.discardLabelSpan(S);
    return;
  }
  const bool HasPreamble = Boundary == ExtentEnd::Preamble;
  const bool NextDefinition = Boundary == ExtentEnd::Definition;
  auto Size = Span - (HasPreamble ? 4 : 0);
  if (PreviouslyPublished && HasPreamble) {
    S.Size = Size;
    return;
  }
  const auto *Hot = fileBytes(E.Image, S.Addr, Size, true);
  if (!Hot)
    return;
  const auto Sites =
      Layout != ExtentLayout::Plain ? Region.Patches : ExtentEvidence::Sites{};
  // A kernel with inline checks can have type words never observed at
  // any call. Only consider a one-word gap before an independent BTF
  // definition or at an unallocated encoding. A possible transfer or
  // patch site is not a gap. Prove every preceding word reachable and
  // every path closed below. Do not claim the word as a type or as data.
  bool TypeTailShrunk = false;
  const bool CheckedTail = Boundary == ExtentEnd::CheckedTail;
  if (!HasPreamble && Boundary != ExtentEnd::Fixed &&
      Boundary != ExtentEnd::Fallback && Boundary != ExtentEnd::GuardedTrap &&
      !CheckedTail && !E.IDs.empty() && Size >= 8) {
    const auto Word = readLE<uint32_t>(Hot + Size - 4);
    if ((isAArch64UnallocatedWord(Word) ||
         (NextDefinition &&
          ((!aarch64::isBranchOrSystem(Word) && !isAArch64BlockEndWord(Word)) ||
           unmappedTransfer(E.Image, Limit - 4, Word)))) &&
        (Sites.empty() || Sites.back().Site != Limit - 4) &&
        !E.reserved(Limit - 4, Region))
      Size -= 4;
    TypeTailShrunk = true;
  }
  if (PreviouslyPublished && Size == Span && Region.Storage.empty() &&
      Region.Patches.empty())
    return;
  const auto &Kernel = E.Kernel;
  if (!Region.Storage.empty()) {
    // The linker can place one or more replacement sequences immediately
    // after a function. Only exclude a contiguous, fully accounted suffix.
    const auto [Begin, End] = Region.Storage.front();
    if (Region.Storage.size() != 1 || Begin <= S.Addr || End != S.Addr + Size ||
        (!Sites.empty() && Sites.back().Site >= Begin))
      return;
    Size = Begin - S.Addr;
  }
  // Once replacement storage or a selector makes the raw kallsyms span
  // insufficient, the walk below becomes the proof of the prepublished
  // extent. A possible inline type word is different: if the shorter
  // proof is contradicted or unavailable, the full label span remains
  // the only boundary.
  bool PossibleTypeTail = TypeTailShrunk;
  if (Span >= 8) {
    if (const auto *Next = fileBytes(E.Image, Limit, 4, true)) {
      const auto *TailBytes = fileBytes(E.Image, S.Addr + Span - 4, 4, true);
      const auto Tail = TailBytes ? readLE<uint32_t>(TailBytes) : 0;
      const auto Entry = readLE<uint32_t>(Next);
      PossibleTypeTail |= Tail && (isFunctionEntryMarkerWordAArch64(Entry) ||
                                   Entry == aarch64::kBTI_JC);
    }
  }
  // A selector only makes the bytes unstable: when neither installed path
  // proves a tighter boundary, the stated span still bounds the body. The
  // span carries that loose information only where the bytes alone could
  // not close exactly at it; publishing an identical number would assert a
  // tightness the mutation defeats. Storage inside the span positively
  // contradicts it instead, so the raw span cannot survive a failed proof.
  if (PreviouslyPublished &&
      (!Region.Storage.empty() || !Region.Patches.empty())) {
    bool LooseSpan = Region.Storage.empty();
    if (Layout != ExtentLayout::Plain && !Region.Patches.empty() &&
        Region.Storage.empty() && S.Size == OwnedSpan) {
      Symbol Probe;
      Probe.Addr = S.Addr;
      Probe.IsFunc = S.IsFunc;
      ExtentWalk Scratch;
      // The probe needs the same table machinery as the real walk: a
      // switch dispatch closes tight through Table.Size rather than
      // through the walked symbol size.
      TableExtent ProbeTable(Table ? Table->Patches
                                   : llvm::ArrayRef<std::pair<va_t, va_t>>{});
      walkExtent<ExtentLayout::Plain>(E, {}, Probe, Limit, Boundary, false,
                                      Scratch, Table ? &ProbeTable : nullptr,
                                      nullptr, AllowZeroFiller);
      LooseSpan =
          Probe.Size != OwnedSpan && ProbeTable.Size != OwnedSpan;
    }
    if (!LooseSpan)
      E.discardLabelSpan(S);
  }
  // Zero filler after a closed body is linker padding, not an instruction
  // that must be reachable. Only an alternative owner needs this proof:
  // publishAlternativeEntries can create its symbol before any length is
  // known. A branch into the filler falls outside the checked prefix.
  if (AllowZeroFiller) {
    while (Size > 4 && !readLE<uint32_t>(Hot + Size - 4))
      Size -= 4;
    if (Size < 4)
      return;
  }
  const auto Last = readLE<uint32_t>(Hot + Size - 4);
  if (!CheckedTail && !branch::A64Branch.matches(Last) &&
      !E.stops(Last, S.Addr + Size - 4) &&
      !((NextDefinition || HasPreamble || Boundary == ExtentEnd::GuardedTrap) &&
        endsBeforeDefinition(Last)))
    return;
  enum : uint8_t { Unseen, Queued, Visited };
  bool Enters = false, Returns = false;
  const uint64_t Words = Size / 4;
  constexpr bool Split = Layout == ExtentLayout::Split;
  const uint64_t Total = Words + (Split ? Cold->Size / 4 : 0);
  auto &State = Walk.State;
  State.assign(Total, Unseen);
  auto *const Marks = State.data();
  auto &Pending = Walk.Pending;
  Pending.assign(1, 0);
  auto &Called = Walk.Called;
  Called.clear();
  uint64_t VisitedWords = 0;
  const bool CheckCalls = Size < Span || !Copies.Names.empty();
  const bool Record = Walk.Record;
  bool DispatchSeen = false;
  while (!Pending.empty()) {
    uint64_t I = Pending.pop_back_val();
    if (Marks[I] == Visited)
      continue;
    // The two file ranges have disjoint indices in one worklist.
    // Every transfer uses its own PC. Only explicit branches may move
    // from one range to the other, never a fallthrough.
    const bool InCold = Split && I >= Words;
    const va_t Start = InCold ? Cold->Start : S.Addr;
    const uint8_t *Body = InCold ? Cold->Body : Hot;
    const auto Base = InCold ? Words : 0;
    const auto End = InCold ? Total : Words;
    auto queue = [&](uint64_t To) {
      if (Split) {
        const va_t Address = Start + To;
        if (Address - Cold->Start < Cold->Size) {
          Enters |= !InCold && Address == Cold->Start;
          To = Size + (Address - Cold->Start);
        } else if (Address - S.Addr < Size) {
          Returns |= InCold && Address > S.Addr;
          To = Address - S.Addr;
        } else {
          return false;
        }
      } else if (To >= Size) {
        return false;
      }
      if (To % 4)
        return false;
      if (Marks[To / 4] == Unseen) {
        Marks[To / 4] = Queued;
        Pending.push_back(To / 4);
      }
      return true;
    };
    auto Selector = llvm::lower_bound(
        Sites, Start + (I - Base) * 4,
        [](const auto &Patch, va_t PC) { return Patch.Site < PC; });
    const auto nextPatch = [&] {
      return Selector == Sites.end() ? InvalidVA : Selector->Site;
    };
    auto Patch = nextPatch();
    // Walk contiguous instructions directly. Only queue branch targets,
    // at most once per word, even when a loop has several back edges.
    for (;; ++I) {
      if (I == End)
        return;
      if (Marks[I] == Visited)
        break;
      Marks[I] = Visited;
      ++VisitedWords;
      const auto Offset = (I - Base) * 4;
      const auto Site = Start + Offset;
      if (Layout != ExtentLayout::Plain && Patch == Site) {
        if (Selector->Target == InvalidVA ||
            (Split && Selector->Target - S.Addr >= Size) ||
            !queue(Selector->Target - Start))
          return;
        ++Selector;
        Patch = nextPatch();
        continue;
      }
      const auto Word = readLE<uint32_t>(Body + Offset);
      // Outside major opcode 101x, only UDF and the unallocated
      // groups (all in 00xx) can stop this walk.
      if (!aarch64::isBranchOrSystem(Word)) {
        if (!(Word & 0x18000000u) &&
            (!(Word >> 16) || isAArch64UnallocatedWord(Word)))
          return;
        continue;
      }
      if (branch::A64BranchOrLink.matches(Word)) {
        if (branch::A64Branch.matches(Word)) {
          if (!queue(Offset + branch::a64BranchDisplacement(Word)) &&
              !(CheckedTail && Site == Limit - 4))
            return;
          break;
        }
        // Check a direct call's destination once.
        const auto Target = branch::a64BranchTarget(Word, Site);
        if (Record)
          Walk.Direct.push_back({size_t(Offset), Target.value_or(InvalidVA)});
        if (Split && (!Target || *Target - Cold->Start < Cold->Size ||
                      *Target - S.Addr < Span))
          return;
        const auto Hints = Target ? E.CallHints[E.bucket(*Target)] : 0;
        if ((Hints & ExtentEvidence::MayStop) && E.NoReturn.contains(*Target))
          break;
        if (CheckCalls) {
          if (!Target || (*Target >= S.Addr + Size && *Target < Limit))
            return;
          if (!(Hints & ExtentEvidence::MayName))
            continue;
          const auto It = Copies.Names.find(*Target);
          if (It != Copies.Names.end() &&
              (!It->second.empty() ||
               (Table && !dataPatchIn(Table->Patches, Site, Site + 4) &&
                !E.Image.hasUnappliedCodeRelocation(Site, 4))))
            Called.push_back(*Target);
        }
        continue;
      }
      if (auto Delta = kernelConditionalDisplacement(Word)) {
        if (!queue(Offset + *Delta))
          return;
        continue;
      }
      if (E.stops(Word, Site))
        break;
      if (Word == kAArch64LinuxBugWord && Kernel.isWarningAt(Site, E.Image))
        continue;
      // An interior BRK contributes no successor. Every later word must
      // be reached independently. This establishes no trap semantics.
      if ((Word & 0xffe0001fu) == 0xd4200000u) {
        if (isAArch64ResumableBreakCode((Word >> 5) & 0xffff))
          return;
        // Require the complete KCFI sequence and its success edge.
        if (isCheckTrap(Word) &&
            (Offset < 20 || I + 1 == End || Marks[I + 1] == Unseen ||
             !checkedTypeID(Body + Offset - 20)))
          return;
        break;
      }
      // BRAA and BRAB, like BR, have no fallthrough. Only a call in
      // the register branch group can reach the next word here.
      if (isAArch64BlockEndWord(Word) ||
          (aarch64::isBranchRegisterGroup(Word) && !isAArch64CallWord(Word))) {
        if (CheckedTail && Site == Limit - 4)
          break;
        // Size already excludes any fully described replacement suffix.
        // Check every case against this same limit. Calls and selectors
        // may not reach the suffix either.
        if (!Table || !branch::A64BranchRegister.matches(Word) ||
            !localDispatch(E, *Table, Sites, Body, Start, Size, Offset,
                           queue)) {
          if (PreviouslyPublished)
            E.discardLabelSpan(S);
          return;
        }
        DispatchSeen = true;
        break;
      }
    }
    // Fallthrough may already have covered every queued destination.
    if (VisitedWords == Total)
      break;
  }
  if constexpr (Layout == ExtentLayout::Plain) {
    // A separately bounded fallback can align a later branch target
    // after RET. Every gap must be NOPs between that return and another
    // reached block. Never use padding to enlarge the dispatcher's arm.
    if (Boundary == ExtentEnd::Fallback && VisitedWords != Total) {
      if (Marks[Total - 1] != Visited)
        return;
      for (uint64_t I = 1; I < Total; ++I) {
        if (Marks[I] == Visited)
          continue;
        if (readLE<uint32_t>(Hot + I * 4) != aarch64::kNop ||
            (Marks[I - 1] == Visited &&
             readLE<uint32_t>(Hot + I * 4 - 4) != 0xd65f03c0))
          return;
        ++VisitedWords;
      }
    }
  }
  if (VisitedWords == Total && (!Split || (Enters && Returns))) {
    if (DispatchSeen) {
      if (Table->guarded(Hot, State))
        Table->Size = Size;
      return;
    }
    S.Size = Size;
    // The stored body can close even if an unmodelled alternative
    // could change which calls run when installed.
    if (!Called.empty() && !dataPatchIn(E.Unresolved, S.Addr, S.Addr + Size))
      llvm::append_range(Copies.Called, Called);
  }
}
// Most entries have one file range and no run-time selectors.
// Select the layout once. Patched entries with one range also avoid
// the cold-range checks. All layouts still check replacement storage.
void refineExtent(const ExtentEvidence &E,
                  const ExtentEvidence::Interval &Region, Symbol &S, va_t Limit,
                  ExtentEnd Boundary, bool PreviouslyPublished,
                  ExtentWalk &Walk, TableExtent *Table = nullptr,
                  const ColdExtent *Cold = nullptr,
                  bool AllowZeroFiller = false) {
  // A complete template proof already accounts for every mutable byte.
  if (PreviouslyPublished)
    if (const auto It = E.Kernel.ProvedFunctionExtents.find(S.Addr);
        It != E.Kernel.ProvedFunctionExtents.end() && It->second == S.Size)
      return;
  if (Cold)
    walkExtent<ExtentLayout::Split>(E, Region, S, Limit, Boundary,
                                    PreviouslyPublished, Walk, Table, Cold,
                                    AllowZeroFiller);
  else if (Region.Patches.empty())
    walkExtent<ExtentLayout::Plain>(E, Region, S, Limit, Boundary,
                                    PreviouslyPublished, Walk, Table, nullptr,
                                    AllowZeroFiller);
  else
    walkExtent<ExtentLayout::Patched>(E, Region, S, Limit, Boundary,
                                      PreviouslyPublished, Walk, Table, nullptr,
                                      AllowZeroFiller);
}

// Replacement instructions can separate the last executed word from
// a KCFI identifier. Prove the preceding body independently, including
// its exits and all transfers into the suffix. The stored bytes have
// no fallthrough here. Do not publish a size or classify new data.
bool typeAfterStorage(const ExtentEvidence &E,
                      const ExtentEvidence::Interval &Region, va_t Start,
                      va_t Entry, uint32_t First) {
  if (Region.Storage.size() != 1 || E.IDs.empty() ||
      (!isFunctionEntryMarkerWordAArch64(First) && First != aarch64::kBTI_JC))
    return false;
  const auto [Begin, End] = Region.Storage.front();
  if (Begin <= Start || End != Entry - 4 || E.reserved(End, Region) ||
      E.Image.IsRelocatable ||
      E.Image.hasUnappliedCodeRelocation(Start, Entry - Start + 4) ||
      dataPatchIn(E.Unresolved, Start, Entry) ||
      markedDataIn(E.Image, Start, Begin))
    return false;
  const auto *Word = fileBytes(E.Image, End, 4, true);
  if (!Word || !E.IDs.contains(readLE<uint32_t>(Word)))
    return false;
  Symbol Prior;
  Prior.Addr = Start;
  ExtentWalk Scratch;
  refineExtent(E, Region, Prior, Entry, ExtentEnd::Preamble, false, Scratch);
  return Prior.Size == Begin - Start;
}

bool callPad(uint32_t W) {
  return W == aarch64::kBTI_C || AArch64SignLR.matches(W);
}

// A B immediately after BTI can dispatch to an independent fallback.
// Its alternative is a NOP, not a call: only that arm reaches the body
// after the selector. Neither walk may reach the replacement suffix.
struct AlternativeDispatch {
  size_t Index;
  va_t End, Limit, Target;
};

bool closedDispatch(const ExtentEvidence &E, va_t Start,
                    const AlternativeDispatch &D, const Symbol &Fallback) {
  const auto &K = E.Kernel;
  if (D.End < Start + 12 || !Fallback.Size || Fallback.IsBoundaryGuess ||
      (D.Target >= Start && D.Target < D.Limit) ||
      (D.Target < Start && Fallback.Size > Start - D.Target) ||
      E.Image.isFunctionContinuationAt(D.Target) ||
      E.Image.isFunctionContinuationAt(Start))
    return false;
  const auto &Alts = K.Alternatives;
  const auto It = llvm::lower_bound(
      Alts, Start + 4, [](const auto &A, va_t PC) { return A.Site < PC; });
  if (It == Alts.end() || It->Site != Start + 4 || It->Size != 4 ||
      !It->ReplacementNops || It->DirectTarget != D.Target ||
      It->Replacement - D.End >= D.Limit - D.End ||
      hasPatch(K.AlternativeSites, Start, Start + 4) ||
      hasPatch(K.AlternativeSites, Start + 8, D.Limit) ||
      hasForeignSite(K, Start, Start + 8) ||
      dataPatchIn(E.Unresolved, Start, D.Limit) ||
      E.Image.hasUnappliedCodeRelocation(Start, D.Limit - Start))
    return false;
  const auto *Entry = fileBytes(E.Image, Start, 8, true);
  const auto *To = fileBytes(E.Image, D.Target, 4, true);
  if (!Entry || readLE<uint32_t>(Entry) != aarch64::kBTI_C || !To ||
      (!callPad(readLE<uint32_t>(To)) && !K.hasSingleGlobalTextLabel(D.Target)))
    return false;
  const auto Closed = [&](va_t Begin, va_t End, ExtentEnd Boundary) {
    if (hasPatch(K.AlternativeSites, Begin, End) ||
        hasForeignSite(K, Begin, End) || markedDataIn(E.Image, Begin, End) ||
        E.Image.hasUnappliedCodeRelocation(Begin, End - Begin))
      return false;
    Symbol Body;
    Body.Addr = Begin;
    ExtentWalk Scratch;
    refineExtent(E, {}, Body, End, Boundary, false, Scratch);
    if (Body.Size != End - Begin)
      return false;
    // The ordinary extent walk follows call continuations, not callees.
    // Limit both arms to leaves: a BL could enter the replacement run.
    const auto *Code = fileBytes(E.Image, Begin, Body.Size, true);
    for (uint64_t Off = 0; Off < Body.Size; Off += 4)
      if (isAArch64CallWord(readLE<uint32_t>(Code + Off)))
        return false;
    return true;
  };
  return Closed(Start + 8, D.End, ExtentEnd::Fixed) &&
         Closed(D.Target, D.Target + Fallback.Size, ExtentEnd::Fallback);
}

// Both sides of a possible gap must have a single strong label and an
// instruction suitable for an indirect call. Callers check adjacency.
bool namedCallPads(const ExtentEvidence &E, size_t Index, uint32_t First) {
  if (!callPad(First))
    return false;
  const auto &Kernel = E.Kernel;
  const auto Start = Kernel.EmbeddedTextStarts[Index - 1];
  const auto *Body = fileBytes(E.Image, Start, 4, true);
  if (!Body || !callPad(readLE<uint32_t>(Body)))
    return false;
  const auto Sole = [&](size_t I) {
    return Kernel.LocalTextStarts[I] ||
           Kernel.EmbeddedTextNames->anyName(
               I, [](llvm::StringRef, bool Global) { return Global; });
  };
  return Sole(Index - 1) && Sole(Index);
}

// A bounds check can branch to a trap outlined after the return path.
// Without a typed successor, require a direct conditional edge to the
// last executed word and two stable call pads. A replacement suffix
// is not part of the body. Keep the length out of all ABI proofs.
uint64_t guardedTrapSize(const ExtentEvidence &E,
                         const ExtentEvidence::Interval &Region,
                         llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                         size_t Index, uint32_t First) {
  if (E.Image.IsRelocatable || !namedCallPads(E, Index, First))
    return 0;
  const auto &Kernel = E.Kernel;
  const auto Start = Kernel.EmbeddedTextStarts[Index - 1];
  const auto Entry = Kernel.EmbeddedTextStarts[Index];
  const auto Limit =
      Region.Storage.empty() ? Entry : Region.Storage.front().first;
  if (Limit <= Start || Limit > Entry)
    return 0;
  const auto Size = Limit - Start;
  const auto *Body = fileBytes(E.Image, Start, Size, true);
  const auto Sites = Region.Patches;
  if (Size < 16 || !Body ||
      !endsBeforeDefinition(readLE<uint32_t>(Body + Size - 4)) ||
      (!Sites.empty() &&
       (Sites.front().Site == Start || Sites.back().Site >= Limit - 4)) ||
      dataPatchIn(DataPatches, Start, Start + 4) ||
      dataPatchIn(DataPatches, Limit - 4, Limit) ||
      dataPatchIn(DataPatches, Entry, Entry + 4) ||
      dataPatchIn(E.Unresolved, Start, Entry + 4) ||
      markedDataIn(E.Image, Start, Limit) ||
      E.Image.hasUnappliedCodeRelocation(Start, Entry - Start + 4))
    return 0;
  // The loader removed overlapping alternatives. A multiword copy can
  // still cover the guard or either boundary from an earlier patch site.
  const auto &Alts = Kernel.Alternatives;
  const auto Begin = llvm::upper_bound(Alts, Start, [](va_t PC, const auto &A) {
    return PC < A.continuation();
  });
  for (uint64_t At = 4; At < Size - 8; At += 4) {
    const auto Word = readLE<uint32_t>(Body + At);
    const auto Delta = branch::a64ConditionalBranchDisplacement(Word);
    if (!Delta || At + *Delta != Size - 4)
      continue;
    // AL/NV and comparisons of the zero register are not guards.
    if (branch::A64ConditionalBranch.matches(Word) ? (Word & 14) == 14
                                                   : (Word & 31) == 31)
      continue;
    const auto Guard = Start + At;
    if (dataPatchIn(DataPatches, Guard, Guard + 4) ||
        llvm::any_of(Sites, [&](const auto &P) { return P.Site == Guard; }))
      continue;
    // Accept static keys, NOP/branch selectors and a linear replacement
    // of an interior sequence. The walk must close both paths, including
    // the stored instructions, and account for the full storage suffix.
    for (auto I = Begin; I != Alts.end() && I->Site < Entry; ++I)
      if (I->Site <= Start || I->continuation() > Limit - 4 ||
          (I->Site <= Guard && Guard < I->continuation()) ||
          (!I->LinearReplacement &&
           !(I->Size == 4 && I->DirectTarget != InvalidVA) &&
           !(I->Size == 4 && I->ReplacementNops && [&] {
             const auto *Bytes = fileBytes(E.Image, I->Site, 4, true);
             if (!Bytes)
               return false;
             const auto Original = readLE<uint32_t>(Bytes);
             const bool Call = branch::A64BranchOrLink.matches(Original) &&
                               !branch::A64Branch.matches(Original);
             return Call || (Original & 0xffe0001fu) == 0xd4200000u ||
                    Original == 0xd65f03c0u;
           }())))
        return 0;
    Symbol Closed;
    Closed.Addr = Start;
    ExtentWalk Scratch;
    refineExtent(E, Region, Closed, Entry, ExtentEnd::GuardedTrap, false,
                 Scratch);
    return Closed.Size == Size ? Size : 0;
  }
  return 0;
}

// The linker can split a function into a hot interval and a separately
// labelled .cold interval. Prove only the hot symbol's contiguous length.
// Keep this result out of every argument and calling-convention proof.
class SplitExtents {
  llvm::DenseMap<llvm::StringRef, const Symbol *> Parts;
  llvm::SmallVector<std::pair<size_t, uint64_t>, 8> Sizes;

public:
  void index(const KernelSymbols &Symbols) {
    for (const auto &Part : Symbols.ColdParts) {
      llvm::StringRef Name = Part.Name;
      if (!Name.consume_back(".cold") || Name.empty())
        continue;
      auto [It, Fresh] = Parts.try_emplace(Name, &Part);
      if (!Fresh)
        It->second = nullptr;
    }
  }

  bool empty() const { return Parts.empty(); }

  void consider(const ExtentEvidence &E, const ExtentEvidence::Interval &Region,
                llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                const DefinitionIndex &Definitions, size_t Index,
                size_t Previous, ExtentEnd Boundary) {
    const auto &Image = E.Image;
    const auto &Kernel = E.Kernel;
    const auto &Hot = Image.Symbols[Previous];
    const auto *Cold = Parts.lookup(Hot.Name);
    if (!Cold || !Cold->Size || Cold->Size % 4 ||
        Cold->Size > InvalidVA - Cold->Addr || Image.IsRelocatable)
      return;
    const auto [Name, Global, Direct, NVHEPair, ID] =
        Definitions.Entries[Index - 1];
    const auto At = Definitions.ByAddress.find(Cold->Addr);
    const auto Limit = Kernel.EmbeddedTextStarts[Index];
    const auto End = Cold->Addr + Cold->Size;
    if (!At || Name.empty() || Name != Hot.Name ||
        (!Global && !Kernel.LocalTextStarts[Index - 1]) ||
        !Kernel.LocalTextStarts[*At] ||
        !Definitions.Entries[*At].Name.empty() ||
        Kernel.EmbeddedTextNames->limit(*At) != End ||
        (Hot.Addr < End && Cold->Addr < Limit) || !Region.Storage.empty() ||
        dataPatchIn(DataPatches, Hot.Addr, Limit) ||
        dataPatchIn(DataPatches, Cold->Addr, End) ||
        dataPatchIn(Kernel.ReplacementRanges, Cold->Addr, End) ||
        Image.hasUnappliedCodeRelocation(Hot.Addr, Limit - Hot.Addr) ||
        Image.hasUnappliedCodeRelocation(Cold->Addr, Cold->Size))
      return;
    const auto *Bytes = fileBytes(Image, Cold->Addr, Cold->Size, true);
    if (!Bytes || isFunctionEntryMarkerWordAArch64(readLE<uint32_t>(Bytes)) ||
        readLE<uint32_t>(Bytes) == aarch64::kBTI_JC)
      return;
    const auto First = llvm::lower_bound(
        E.Selectors, Cold->Addr,
        [](const auto &Patch, va_t PC) { return Patch.Site < PC; });
    if (First != E.Selectors.end() && First->Site < End)
      return;
    // The cold end also needs a terminator. A local label alone
    // cannot turn a breakpoint into a proven end of the other range.
    const auto Last = readLE<uint32_t>(Bytes + Cold->Size - 4);
    if ((!branch::A64Branch.matches(Last) && !E.stops(Last, End - 4)) ||
        markedDataIn(Image, Cold->Addr, End))
      return;
    const ColdExtent Fragment{Cold->Addr, Bytes, Cold->Size};
    ExtentWalk Scratch;
    Symbol Closed;
    Closed.Addr = Hot.Addr;
    refineExtent(E, Region, Closed, Limit, Boundary, false, Scratch, nullptr,
                 &Fragment);
    if (Closed.Size && Closed.Size != Hot.Size &&
        !markedDataIn(Image, Hot.Addr, Hot.Addr + Closed.Size))
      Sizes.emplace_back(Previous, Closed.Size);
  }

  void apply(BinaryImage &Image) const {
    for (const auto &[Index, Size] : Sizes) {
      auto &Length = Image.Symbols[Index].Size;
      if (!Length || Length > Size)
        Length = Size;
    }
  }
};

// A previously sized caller needs no further work unless it can
// supply a direct call to a named local. The scan cannot establish a
// call. A possible match still requires closing the entire interval.
bool mayCallLocal(const ExtentEvidence &E, const LocalCopies &Copies,
                  va_t Start, uint64_t Size) {
  const auto *Bytes = fileBytes(E.Image, Start, Size, true);
  if (!Bytes)
    return false;
  for (uint64_t Offset = 0; Offset + 4 <= Size; Offset += 4) {
    const auto Word = readLE<uint32_t>(Bytes + Offset);
    if (!branch::A64BranchLink.matches(Word))
      continue;
    const auto Target = branch::a64BranchTarget(Word, Start + Offset);
    if (Target && (E.CallHints[E.bucket(*Target)] & ExtentEvidence::MayName) &&
        !Copies.Names.lookup(*Target).empty())
      return true;
  }
  return false;
}

// An existing symbol can come from the owner of a runtime patch. The
// next label can also lack an entry of its own. In either case, check
// the exact interval before using a BL to disambiguate local BTF names.
// Neither a prior size nor an unbound label proves that the call runs.
uint64_t checkCaller(const ExtentEvidence &E,
                     const ExtentEvidence::Interval &Region,
                     const Symbol &Caller, size_t Index, va_t Limit,
                     bool Published, ExtentWalk &Walk) {
  const auto Start = Caller.Addr;
  if (Published) {
    if (Caller.Size < 8 || Caller.Size > Limit - Start ||
        !mayCallLocal(E, Walk.Copies, Start, Caller.Size) ||
        !E.Kernel.EmbeddedTextNames->supports(Index, Start, Caller.Size,
                                              Caller.Name))
      return 0;
    Limit = Start + Caller.Size;
  }
  const auto &Image = E.Image;
  // The interval runs up to the next label and can include replacement
  // storage starting at or beyond the end of a shorter, known caller.
  if (Image.IsRelocatable ||
      (!Region.Storage.empty() && Region.Storage.front().first < Limit) ||
      dataPatchIn(E.Unresolved, Start, Limit) ||
      Image.hasUnappliedCodeRelocation(Start, Limit - Start) ||
      markedDataIn(Image, Start, Limit))
    return 0;
  const auto Patches =
      Region.Patches.take_while([&](const auto &P) { return P.Site < Limit; });
  Symbol Checked;
  Checked.Addr = Start;
  refineExtent(E, {Patches, {}}, Checked, Limit, ExtentEnd::Fixed, false, Walk);
  return Checked.Size;
}

// A called copy can have the same selectors and trailing storage as an
// ordinary definition. Its length does not authorize interpreting a
// patchable body as a fixed sequence of argument or pointer operations.
struct CalledBody {
  uint64_t Size = 0;
  bool Unpatched = false;
  bool IndependentBoundary = false;
};

// A final block may branch back to an earlier block that returns. The
// walk has already reached every word, so the return on another path
// must be reachable. A self-loop or a tail transfer cannot stand in for it.
bool returnsInCalledBody(const BinaryImage &Image, va_t Start, uint64_t Size) {
  if (Size < 8)
    return false;
  const auto *Body = fileBytes(Image, Start, Size, true);
  if (!Body)
    return false;
  constexpr uint32_t Return = 0xd65f03c0;
  const auto Last = readLE<uint32_t>(Body + Size - 4);
  if (Last == Return)
    return true;
  if (!branch::A64Branch.matches(Last))
    return false;
  const auto Site = Start + Size - 4;
  const auto Target = branch::a64BranchTarget(Last, Site);
  if (!Target || *Target < Start || *Target >= Site)
    return false;
  for (uint64_t Off = 0; Off < Size - 4; Off += 4)
    if (readLE<uint32_t>(Body + Off) == Return)
      return true;
  return false;
}

// A plain straight-line suffix can be a call target without being an
// independently established body. Require interior control flow before
// using its sole text label; the final terminator alone is not evidence.
bool hasInteriorControlTransfer(const BinaryImage &Image, va_t Start,
                                uint64_t Size) {
  if (Size < 8)
    return false;
  const auto *Body = fileBytes(Image, Start, Size, true);
  if (!Body)
    return false;
  for (uint64_t Off = 0; Off < Size - 4; Off += 4)
    if (hasControlTransfer(readLE<uint32_t>(Body + Off)))
      return true;
  return false;
}

// Check a callee independently. Calls made by this body cannot establish
// further entries. Without a BTF spelling, require an unpatched body and
// a reachable return. A gap also needs independent boundary evidence.
CalledBody calledExtent(const ExtentEvidence &E, const DefinitionIndex &D,
                        size_t Index, bool RequireReturn,
                        llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                        ExtentEvidence::Interval &Remaining) {
  const auto &Kernel = E.Kernel;
  const auto Entry = Kernel.EmbeddedTextStarts[Index];
  const auto Limit = Kernel.EmbeddedTextNames->limit(Index);
  if (Limit == InvalidVA || Limit <= Entry || (Limit - Entry) % 4 ||
      E.Image.IsRelocatable ||
      E.Image.hasUnappliedCodeRelocation(Entry, Limit - Entry))
    return {};
  // Call targets are sorted. Skip intervening labels and collect only
  // sites and replacement ranges belonging to this interval.
  Remaining.takeBefore(Entry);
  const auto Region = Remaining.takeBefore(Limit);
  const bool Unpatched = Region.Patches.empty() && Region.Storage.empty() &&
                         !dataPatchIn(DataPatches, Entry, Limit);
  if (!Unpatched && (RequireReturn || dataPatchIn(E.Unresolved, Entry, Limit)))
    return {};
  ExtentEnd Boundary = ExtentEnd::Label;
  if (Index + 1 < Kernel.EmbeddedTextStarts.size() &&
      Kernel.EmbeddedTextStarts[Index + 1] == Limit) {
    if (hasTypePreamble(E, Index + 1, Region))
      Boundary = ExtentEnd::Preamble;
    else if (RequireReturn && Index + 1 < D.Entries.size() &&
             D.Entries[Index + 1].Direct && D.Entries[Index + 1].Global)
      Boundary = ExtentEnd::Definition;
  }
  if (markedDataIn(E.Image, Entry,
                   Limit - (Boundary == ExtentEnd::Preamble ? 4 : 0)))
    return {};
  ExtentWalk Scratch;
  Symbol Callee;
  Callee.Addr = Entry;
  refineExtent(E, Region, Callee, Limit, Boundary, false, Scratch);
  if (RequireReturn &&
      ((Callee.Size != Limit - Entry && Boundary == ExtentEnd::Label) ||
       !returnsInCalledBody(E.Image, Entry, Callee.Size)))
    return {};
  return {Callee.Size, Unpatched,
          Callee.Size && Boundary != ExtentEnd::Label &&
              Callee.Size + 4 == Limit - Entry};
}

bool stableInstructions(const ExtentEvidence &E, va_t Begin, uint64_t Size,
                        llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                        ExtentEvidence::Sites *Controls = nullptr) {
  if (!Size || Size % 4 || Size > InvalidVA - Begin)
    return false;
  const auto End = Begin + Size;
  const auto First =
      llvm::lower_bound(E.Selectors, Begin, [](const auto &P, va_t Address) {
        return P.Site < Address;
      });
  if (First != E.Selectors.end() && First->Site < End) {
    if (!Controls)
      return false;
    *Controls = ExtentEvidence::Sites(E.Selectors)
                    .drop_front(First - E.Selectors.begin())
                    .take_while([&](const auto &P) { return P.Site < End; });
  }
  if (markedDataIn(E.Image, Begin, End) ||
      dataPatchIn(E.Unresolved, Begin, End) ||
      dataPatchIn(E.Kernel.ReplacementRanges, Begin, End) ||
      dataPatchIn(DataPatches, Begin, End) ||
      E.Image.hasUnappliedCodeRelocation(Begin, Size))
    return false;
  return true;
}

// The alternative pass publishes extents before the declaration walk. Its
// symbol can still receive a type if the same unique global names it, and
// neither word used by contradictsEntryTest can be replaced at boot.
bool stableAlternativeOwner(const ExtentEvidence &E, const Symbol &S,
                            size_t Index,
                            llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
  const auto &Names = *E.Kernel.EmbeddedTextNames;
  // A later patch can leave the end unknown. Prove the two words
  // independently, without extending a known short symbol.
  if ((S.Size && S.Size < 8) ||
      (!S.Size && !fileBytes(E.Image, S.Addr, 8, true)))
    return false;
  return !E.Kernel.RoutineABIs.contains(S.Addr) &&
         Names.fits(Index, S.Addr, 8) &&
         stableInstructions(E, S.Addr, 8, DataPatches) &&
         Names.anyName(Index, [&](llvm::StringRef Name, bool Global) {
           return Global && Name == S.Name;
         });
}

bool stableCaller(const ExtentEvidence &E, const Symbol &Body,
                  llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                  ExtentEvidence::Sites *Controls = nullptr) {
  return Body.IsFunc &&
         stableInstructions(E, Body.Addr, Body.Size, DataPatches, Controls);
}

// Match a bijection between x1..xN and x19..x(18+N). Save order
// is immaterial, but each callback argument must return to its own
// position. Some compilers mask a boolean on the way out of the loop
// header, others on the way into the call.
struct TraceCopies {
  const types::BTFScalarDefinition &Decl;
  unsigned Saved[7]{};
  unsigned Passed = 0;

  bool save(uint32_t W, std::optional<uint8_t> Bools = std::nullopt) {
    const bool Mask = (W & 0xfffffc00) == 0x12000000;
    const unsigned R = W & 31, P = (W >> (Mask ? 5 : 16)) & 31;
    if (R < 19 || R >= 18 + Decl.Parameters.size() || Saved[R - 19] || !P ||
        P >= Decl.Parameters.size() ||
        (Bools && Mask != bool(*Bools & (1u << P))) || !matches(W, P, Mask))
      return false;
    Saved[R - 19] = P;
    return true;
  }

  bool pass(uint32_t W, bool AllowMask = false) {
    const bool Mask = AllowMask && (W & 0xfffffc00) == 0x12000000;
    const unsigned R = (W >> (Mask ? 5 : 16)) & 31, P = W & 31;
    if (R < 19 || R >= 18 + Decl.Parameters.size() || Saved[R - 19] != P ||
        !P || (Passed & (1u << P)) || !matches(W, P, Mask))
      return false;
    Passed |= 1u << P;
    return true;
  }

  bool matches(uint32_t W, unsigned P, bool Mask) const {
    const unsigned Bytes = Decl.Parameters[P].Type.Bytes;
    if (Mask)
      return Bytes == 1;
    return (W & 0x7fe0ffe0) == 0x2a0003e0 && (W >> 31) == (Bytes == 8);
  }
};

// ADRP x8, page followed by LDR xCursor, [x8, #offset].
std::optional<va_t> traceListAddress(uint32_t Page, uint32_t Load, va_t PC,
                                     unsigned Cursor) {
  if ((Page & aarch64::kADRP_FixedBits) != (aarch64::kADRP_Op | 8) ||
      (Load & 0xffc003ff) != (0xf9400100 | Cursor))
    return std::nullopt;
  return *aarch64::decodePCRelativeAddress(Page, PC) +
         (branch::A64AddImm12.extract(Load) << 3);
}

#if defined(NEVERD_ANDROID12_GKI_BUILD)
struct TraceLoop {
  va_t List;
  va_t Call;
};

// The Android 12 DEFINE_TRACE iterator takes one context argument and
// copies the remaining W or X arguments through saved registers for each
// callback. Require that exact loop and its zero result. The source header
// supplies distinctions such as pointer versus unsigned long which the
// register copies by themselves cannot make.
std::optional<TraceLoop>
traceFunctions(const ExtentEvidence &E,
               llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches, size_t Index,
               const types::BTFScalarDefinition &D, uint8_t Bools,
               bool Restricted) {
  const auto &Kernel = E.Kernel;
  if (D.Parameters.size() < 2 || D.Parameters.size() > 8)
    return std::nullopt;
  const unsigned Count = D.Parameters.size() - 1;
  const unsigned Cursor = 19 + Count;
  const unsigned Pairs = (Count + 2) / 2;
  const unsigned Page = 4 + Pairs;
  const unsigned Save = Page + (Restricted ? 2 : 4);
  const unsigned Loop = Save + Count + Restricted;
  const unsigned Call = Loop + Count + 1;
  const unsigned Done = Call + (Restricted ? 4 : 3);
  const unsigned Result = Done + Pairs;
  const unsigned Size = (Result + 5) * 4;
  const va_t Entry = Kernel.EmbeddedTextStarts[Index];
  if (!Kernel.EmbeddedTextNames->fits(Index, Entry, Size) ||
      !stableInstructions(E, Entry, Size, DataPatches))
    return std::nullopt;
  const auto *Code = fileBytes(E.Image, Entry, Size, true);
  if (!Code)
    return std::nullopt;
  const auto Word = [Code](unsigned I) {
    return readLE<uint32_t>(Code + I * 4);
  };
  // PACIASP, shadow call stack push, frame, then matching restores.
  const unsigned Frame = (Pairs + 1) << 16;
  if (Word(0) != 0xd503233f || Word(1) != 0xf800865e ||
      Word(2) != 0xa9c07bfd - Frame || Word(Page - 1) != 0x910003fd ||
      Word(Result) != 0x2a1f03e0 || Word(Result + 1) != 0xa8c07bfd + Frame ||
      Word(Result + 2) != 0xf85f8e5e || Word(Result + 3) != 0xd50323bf ||
      Word(Result + 4) != 0xd65f03c0)
    return std::nullopt;
  for (unsigned I = 1; I <= Pairs; ++I) {
    const unsigned Reg = 19 + 2 * (Pairs - I);
    const uint32_t Store =
        Reg == Cursor ? 0xf90003e0 | (I << 11) | Reg
                      : 0xa90003e0 | (I << 16) | (Reg << 10) | (Reg + 1);
    if (Word(I + 2) != Store || Word(Result - I) != (Store | (1u << 22)))
      return std::nullopt;
  }
  // The ordinary iterator skips an empty list and loads each callback
  // together with its context. Restricted vendor hooks fetch the first
  // callback with a post-index load during the register saves. Each
  // further callback is acquired before advancing by a 24-byte record.
  const auto PC = Entry + Page * 4;
  if (Word(Call) != 0xd63f0100)
    return std::nullopt;
  std::optional<va_t> List;
  if (Restricted) {
    if (Word(Loop) != 0xf85f0000 + (Cursor << 5) ||
        Word(Done - 3) != 0xc8dffc08 + (Cursor << 5) ||
        Word(Done - 2) != 0x91006000 + (Cursor << 5) + Cursor)
      return std::nullopt;
    List = traceListAddress(Word(Page), Word(Page + 1), PC, Cursor);
  } else {
    if (Word(Page + 2) != 0xc8dffd00 + Cursor ||
        Word(Page + 3) != 0xb4000000 + ((Done - (Page + 3)) << 5) + Cursor ||
        Word(Loop) != 0xa9400008 + (Cursor << 5) ||
        Word(Done - 2) != 0xf8418c08 + (Cursor << 5))
      return std::nullopt;
    List = bootDataAddress(Word(Page), Word(Page + 1), PC, 8);
  }
  if (!List ||
      Word(Done - 1) != 0xb5000008 + (((Loop - (Done - 1)) & 0x7ffff) << 5))
    return std::nullopt;

  TraceCopies Copies{D};
  bool Loaded = false;
  for (unsigned I = Save; I < Loop; ++I) {
    const uint32_t W = Word(I);
    if (Restricted && !Loaded && W == 0xf8418408 + (Cursor << 5)) {
      Loaded = true;
      continue;
    }
    if (!Copies.save(W, Bools))
      return std::nullopt;
  }
  if (Restricted && !Loaded)
    return std::nullopt;
  for (unsigned I = 0; I < Count; ++I)
    if (!Copies.pass(Word(Loop + 1 + I)))
      return std::nullopt;
  return TraceLoop{*List, Entry + Call * 4};
}

#endif

// The iterator must load this tracepoint's funcs. Its descriptor names
// the event and points back through a checked CFI slot to this very body.
bool traceDescriptor(const ExtentEvidence &E, const KernelSymbols &Symbols,
                     llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                     va_t Functions, llvm::StringRef Name, va_t Entry,
                     unsigned FuncsOffset = 64, bool Typed = false) {
  const auto &Image = E.Image;
  if (Functions < FuncsOffset || Functions % 8)
    return false;
  const auto *Descriptor =
      fileBytes(Image, Functions - FuncsOffset, FuncsOffset + 8);
  if (!Descriptor || readLE<uint64_t>(Descriptor + FuncsOffset))
    return false;
  const auto Address = [&](unsigned Offset) -> std::optional<va_t> {
    const auto Linked = readLE<uint64_t>(Descriptor + Offset);
    if (!Linked || Linked < Symbols.LinkText ||
        Linked - Symbols.LinkText >= InvalidVA - Image.Base)
      return std::nullopt;
    return Image.Base + (Linked - Symbols.LinkText);
  };
  const auto Text = Address(0), Slot = Address(40);
  if (!Text || !Slot || *Slot % 4)
    return false;
  const auto *Label = fileBytes(Image, *Text, Name.size() + 1);
  if (!Label || Label[Name.size()] ||
      llvm::StringRef(reinterpret_cast<const char *>(Label), Name.size()) !=
          Name)
    return false;
  if (Typed && *Slot == Entry)
    return true;
  const auto [Start, Limit] = Symbols.CFIJumpTable;
  if (*Slot < Start || *Slot >= Limit || Limit - *Slot < 4)
    return false;
  const auto *Thunk = fileBytes(Image, *Slot, 4, true);
  if (!Thunk)
    return false;
  const unsigned Pad = readLE<uint32_t>(Thunk) == aarch64::kBTI_C ? 4 : 0;
  if ((!Pad && !Typed) || *Slot % (4 + Pad) || Limit - *Slot < 4 + Pad ||
      !stableInstructions(E, *Slot, 4 + Pad, DataPatches) ||
      !fileBytes(Image, *Slot, 4 + Pad, true))
    return false;
  const uint32_t B = readLE<uint32_t>(Thunk + Pad);
  return branch::A64Branch.matches(B) &&
         branch::a64BranchTarget(B, *Slot + Pad) == Entry;
}

// A W-register copy cannot distinguish an 8- or 16-bit parameter from
// a 32-bit one. Bind a BTF iterator to an indirect call only through
// its own tracepoint descriptor, record walk and argument copies.
std::optional<va_t>
traceCallback(const ExtentEvidence &E, const KernelSymbols &Symbols,
              size_t Index, llvm::StringRef Event,
              const types::BTFScalarDefinition &D,
              llvm::ArrayRef<std::pair<va_t, va_t>> Patches) {
  if (D.Result.Bytes != 4 || !D.Result.Signed || D.Parameters.size() < 2 ||
      D.Parameters.size() > 8 || D.Parameters.front().Name != "__data" ||
      !D.Parameters.front().Type.Pointer ||
      llvm::none_of(D.Parameters,
                    [](const auto &P) { return P.Type.Bytes < 4; }))
    return std::nullopt;
  const auto &Kernel = E.Kernel;
  const va_t Entry = Kernel.EmbeddedTextStarts[Index];
  const unsigned Count = D.Parameters.size() - 1;
  const unsigned Cursor = 19 + Count;
  const unsigned Pairs = (Count + 2) / 2;
  // Upper bound includes a shadow stack push, a full epilogue before
  // the loop, two callback loads, the inline KCFI check and both edges.
  const unsigned Limit = 4 + Pairs + 4 + Pairs + 4 + 2 * Count + 2 + 6 + 4;
  const auto *Code = fileBytes(E.Image, Entry, Limit * 4, true);
  if (!Code)
    return std::nullopt;
  const auto Word = [Code](unsigned I) {
    return readLE<uint32_t>(Code + I * 4);
  };
  const unsigned Page = 3 + Pairs + (Word(1) == 0xf800865e);
  const va_t PC = Entry + 4 * Page;
  const auto Direct = traceListAddress(Word(Page), Word(Page + 1), PC, Cursor);
  const bool Acquire = Word(Page + 2) == 0xc8dffd00 + Cursor;
  const bool Restricted =
      !Acquire &&
      (!Direct || !branch::A64CompareBranch.matches(Word(Page + 2)));
  const unsigned Test = Page + (Acquire ? 3 : 2);
  const unsigned Exit = Test + 1;
  const bool EarlyReturn =
      !Restricted && Word(Test) == 0xb5000000 + ((Pairs + 5) << 5) + Cursor;
  const unsigned Save = Restricted    ? Page + 1
                        : EarlyReturn ? Exit + Pairs + 4
                                      : Exit;
  const unsigned Loop = Save + Count + (Restricted ? 2 : 0);
  const bool Pair = !Restricted && Word(Loop) == 0xa9400008 + (Cursor << 5);
  const unsigned Transfer = Loop + Count + (Restricted || Pair ? 1 : 2);
  const bool Checked = Word(Transfer) != 0xd63f0100;
  const unsigned Call = Transfer + (Checked ? 6 : 0);
  const unsigned Back = Call + (Restricted && !Checked ? 3 : 2);
  const unsigned Done = Back + 1;
  const unsigned Size = (Done + EarlyReturn) * 4;
  if (!Kernel.EmbeddedTextNames->fits(Index, Entry, Size) ||
      !stableInstructions(E, Entry, Size, Patches) ||
      Word(Call) != 0xd63f0100 ||
      (Checked && !checkedTypeID(Code + Transfer * 4)) ||
      Word(Back) != 0xb5000008 + (((Loop - Back) & 0x7ffff) << 5))
    return std::nullopt;

  // Ordinary iterators skip an empty list and load context and target
  // from the same record. In the cold layout the empty path returns
  // first, and the loop must branch back to that exact epilogue.
  TraceCopies Copies{D};
  std::optional<va_t> List;
  if (Restricted) {
    if (Word(Loop - 1) != 0xf8418408 + (Cursor << 5) ||
        Word(Loop) != 0xf85f0000 + (Cursor << 5))
      return std::nullopt;
    if (Checked) {
      if (Word(Call + 1) != 0xf8418408 + (Cursor << 5))
        return std::nullopt;
    } else if (Word(Call + 1) != 0xc8dffc08 + (Cursor << 5) ||
               Word(Call + 2) != 0x91006000 + (Cursor << 5) + Cursor) {
      return std::nullopt;
    }
  } else {
    if (EarlyReturn) {
      if (Word(Exit) != 0x2a1f03e0 || Word(Save - 1) != 0xd65f03c0 ||
          Word(Done) != 0x14000000 + ((Exit - Done) & 0x3ffffff))
        return std::nullopt;
    } else if (Word(Test) != 0xb4000000 + ((Done - Test) << 5) + Cursor) {
      return std::nullopt;
    }
    if (Checked == Acquire ||
        (!Pair &&
         Word(Loop) != (Checked ? 0xf9400008u : 0xc8dffc08u) + (Cursor << 5)) ||
        Word(Call + 1) != 0xf8418c08 + (Cursor << 5))
      return std::nullopt;
    List =
        Acquire ? bootDataAddress(Word(Page), Word(Page + 1), PC, 8) : Direct;
  }

  // A restricted vendor hook may load the list between argument saves.
  for (unsigned I = Save; I < Loop - Restricted; ++I) {
    const auto W = Word(I);
    if (Restricted && !List) {
      List = traceListAddress(Word(Page), W, PC, Cursor);
      if (List)
        continue;
    }
    if (!Copies.save(W))
      return std::nullopt;
  }
  bool Context = Restricted || Pair;
  for (unsigned I = Loop + 1; I < Transfer; ++I) {
    if (!Context && Word(I) == 0xf9400400 + (Cursor << 5))
      Context = true;
    else if (!Copies.pass(Word(I), true))
      return std::nullopt;
  }
  if (!List || !Context ||
      !(traceDescriptor(E, Symbols, Patches, *List, Event, Entry, 64, true) ||
        (Checked &&
         traceDescriptor(E, Symbols, Patches, *List, Event, Entry, 72, true))))
    return std::nullopt;
  return Entry + Call * 4;
}

#if defined(NEVERD_ANDROID12_GKI_BUILD)

// An unversioned public declaration requires a matching configuration
// as well as the full source release. Only inspect the read-only region
// established by the loader. Never decompress image bytes.
bool matchesBuildConfig(const BinaryImage &Image,
                        const AArch64LinuxKernelMetadata &Kernel) {
  const auto [RO, End] = Kernel.ReadOnlyData;
  constexpr llvm::StringLiteral BeginMark("IKCFG_ST"), EndMark("IKCFG_ED");
  const size_t Size = android12::ConfigSize;
  if (!Size || RO >= End || End - RO < Size + BeginMark.size() + EndMark.size())
    return false;
  const auto *Data = fileBytes(Image, RO, End - RO);
  if (!Data)
    return false;
  const llvm::StringRef Bytes(reinterpret_cast<const char *>(Data), End - RO);
  const size_t Start = Bytes.find(BeginMark);
  if (Start == llvm::StringRef::npos)
    return false;
  const size_t Offset = Start + BeginMark.size();
  return Size <= Bytes.size() - Offset &&
         Bytes.substr(Offset + Size).starts_with(EndMark) &&
         Bytes.find(BeginMark, Offset) == llvm::StringRef::npos &&
         llvm::SHA256::hash(llvm::ArrayRef(Data + Offset, Size)) ==
             android12::ConfigDigest;
}

void allowAlternativeOwners(const ExtentEvidence &E, size_t First, size_t Last,
                            llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                            llvm::DenseMap<va_t, size_t> &Reserved) {
  const auto &Kernel = E.Kernel;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  for (size_t I = First; I < Last; ++I) {
    const Symbol &S = E.Image.Symbols[I];
    const auto Existing = Reserved.find(S.Addr);
    if (Existing == Reserved.end() || Existing->second != I)
      continue;
    const auto Pos = llvm::lower_bound(Starts, S.Addr);
    // Module declarations still require a published extent.
    if (S.Size && Pos != Starts.end() && *Pos == S.Addr &&
        stableAlternativeOwner(E, S, Pos - Starts.begin(), DataPatches))
      Reserved.erase(Existing);
  }
}

struct SourceMatch {
  const android12::SourceDefinition *Source;
  size_t Position;
  bool Internal;
};

// Require a sole strong text definition, or an explicitly weak C
// definition matching the header. A second address invalidates both. An
// export must pass its own version check. Neither an export nor a CFI
// slot may fall back to the unversioned path.
void collectUnversionedTypes(const ExtentEvidence &E,
                             const KernelSymbols &Symbols,
                             llvm::ArrayRef<LinuxKernelExport> Exports,
                             const llvm::DenseMap<va_t, size_t> &Published,
                             ModuleTypes &Declarations,
                             std::vector<SourceMatch> &Matches) {
  const auto &Kernel = E.Kernel;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  const auto [Low, High] = Symbols.CFIJumpTable;
  using android12::SourceDefinition;
  // Text positions fit the checked 24-bit kallsyms count.
  struct Position {
    uint32_t At;
    bool Exported = false;
  };
  const auto Absent = static_cast<uint32_t>(Starts.size());
  std::vector<Position> Found(std::size(android12::Names), Position{Absent});
  for (const auto &X : Exports)
    if (const auto *Ref = android12::lookup(X.Name))
      Found[Ref - android12::Names].Exported = true;

  // Share one pass over the compressed names. Count aliases and
  // alternate suffixes even on entries without a recovered body.
  for (size_t I = 0; I < Starts.size(); ++I)
    Kernel.EmbeddedTextNames->anyName(I, [&](llvm::StringRef Name,
                                             bool Global) {
      const auto Key = unhashedName(unhashedName(Name, '.'), '$');
      const auto *Ref = android12::lookup(Key);
      if (!Ref)
        return false;
      const auto &D = android12::SourceTypes[Ref->Source];
      const bool Local = D.Kind == SourceDefinition::Internal;
      if (Key != Name && !Local)
        return false;
      auto &At = Found[Ref - android12::Names].At;
      if (At == Absent && (Local || Global ||
                           (D.Kind == SourceDefinition::Weak &&
                            Kernel.EmbeddedTextNames->weakDefinition(I, Name))))
        At = I;
      else
        At = Absent + 1;
      return false;
    });
  for (size_t J = 0; J < Found.size(); ++J) {
    const auto [I, Exported] = Found[J];
    if (I >= Absent)
      continue;
    const auto Header = android12::Names[J].Header;
    const auto Source = android12::Names[J].Source;
    const auto &D = android12::SourceTypes[Source];
    // An anchor can corroborate an independent declaration. It does
    // not supply that declaration.
    if (D.Kind == SourceDefinition::Internal ||
        D.Kind == SourceDefinition::Anchor)
      Matches.push_back({&D, I, D.Kind == SourceDefinition::Internal});
    if (Exported)
      continue;
    llvm::StringRef Type;
    if (Header) {
      const auto &H = android12::HeaderTypes[Header];
      if (H.CRC || H.Name.starts_with("__traceiter_"))
        continue;
      Type = H.Type;
    } else if (Source && D.Kind == SourceDefinition::External &&
               !D.Name.starts_with("__traceiter_")) {
      Type = D.Type;
    } else {
      continue;
    }
    const va_t Entry = Starts[I];
    if ((Entry >= Low && Entry < High) || Declarations.contains(Entry) ||
        Kernel.RoutineABIs.contains(Entry) || Published.contains(Entry) ||
        !Kernel.hasEmbeddedFunctionStart(Entry))
      continue;
    const auto *Code = fileBytes(E.Image, Entry, 4, true);
    if (!Code)
      continue;
    auto Sig = cfiSignature(Type);
    if (Sig && !contradictsEntryTest(E.Image, Kernel, I, readLE<uint32_t>(Code),
                                     Sig->Parameters.size()))
      Declarations.try_emplace(Entry, ModulePrototype{0, std::move(*Sig)});
  }
}

class RegisterMasks;
bool readsDirectResult(RegisterMasks &Masks, const uint8_t *Code, va_t Site);
bool matchesInternalInputs(RegisterMasks &Masks, const uint8_t *Code,
                           const Symbol &Body, unsigned Count);

// A local direct call has no CFI slot of its own. Corroborate the file
// by a typed CFI slot with the same suffix, or a path of checked calls
// within the unit to an independently typed function.
// Both source checks join the same ordered text, body and type ranges.
// Use their text positions to skip a binary search for every jump slot.
struct SourceEntry {
  const Symbol *Body = nullptr;
  const types::BTFScalarDefinition *Type = nullptr;
};

void collectInternalTypes(
    llvm::ArrayRef<SourceEntry> Entries, const ExtentEvidence &E,
    const TextLabels &Index, llvm::ArrayRef<Symbol> Bodies,
    llvm::ArrayRef<uint8_t> Indirect,
    llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
    const llvm::DenseMap<va_t, size_t> &Published,
    const llvm::DenseMap<unsigned, llvm::StringRef> &Units,
    const llvm::DenseMap<va_t, unsigned> &Anchors,
    llvm::ArrayRef<SourceMatch> Matches, RegisterMasks &Masks,
    ModuleTypes &Declarations) {
  if (Matches.empty())
    return;
  const auto &K = E.Kernel;
  const auto &Starts = K.EmbeddedTextStarts;
  struct Node {
    unsigned Unit, Id;
  };
  // Class zero means the unit is corroborated. A link can only connect
  // two definitions from the same source file. It never copies a type.
  llvm::DenseMap<va_t, Node> Nodes;
  llvm::DenseSet<unsigned> Corroborated;
  llvm::DenseSet<unsigned> Needed;
  for (const auto &[D, I, Internal] : Matches)
    if (Internal && K.LocalTextStarts[I] && Entries[I].Body && !Entries[I].Type)
      Needed.insert(D->Unit);
  for (const auto &[Entry, Unit] : Anchors) {
    if (!Needed.contains(Unit))
      continue;
    Nodes.try_emplace(Entry, Node{Unit, 0});
    Corroborated.insert(Unit);
  }
  for (const auto &[D, I, Internal] : Matches) {
    if (Internal || !Needed.contains(D->Unit))
      continue;
    const auto Entry = Starts[I];
    if (Published.contains(Entry) || K.RoutineABIs.contains(Entry) ||
        Indirect[I] || !K.hasEmbeddedFunctionStart(Entry))
      continue;
    const auto Known = Declarations.find(Entry);
    if (Known == Declarations.end())
      continue;
    if (!matchesSourceType(D->Type, Known->second.Signature))
      continue;
    Nodes.try_emplace(Entry, Node{D->Unit, 0});
    Corroborated.insert(D->Unit);
  }
  if (Nodes.empty())
    return;
  struct Candidate {
    va_t Entry;
    types::BTFScalarDefinition Signature;
    bool ResultObserved;
  };
  std::vector<Candidate> Pending;
  Needed.clear();
  llvm::IntEqClasses Links(static_cast<unsigned>(Matches.size()) + 1);
  for (const auto &[D, I, Internal] : Matches) {
    if (!Internal || !Corroborated.contains(D->Unit) || !K.LocalTextStarts[I])
      continue;
    const auto Entry = Starts[I];
    if (Published.contains(Entry) || Indirect[I] ||
        K.RoutineABIs.contains(Entry) || Declarations.contains(Entry) ||
        Nodes.contains(Entry))
      continue;
    const auto *It = Entries[I].Body;
    if (!It || Entries[I].Type || !It->Size ||
        !K.EmbeddedTextNames->fits(I, Entry, It->Size) ||
        !K.EmbeddedTextNames->soleLocal(I, It->Name))
      continue;
    const llvm::StringRef Full = It->Name;
    if (unhashedName(Full, '$') != D->Name)
      continue;
    const auto Suffix = Full.drop_front(D->Name.size());
    if (!Suffix.empty() && Suffix != Units.lookup(D->Unit))
      continue;
    const auto *Code = fileBytes(E.Image, Entry, It->Size, true);
    auto Sig = cfiRegisters(D->Type);
    if (!Code || !Sig ||
        contradictsEntryTest(E.Image, K, I, readLE<uint32_t>(Code), Sig->Count))
      continue;
    if (!stableInstructions(E, Entry, It->Size, DataPatches) ||
        !matchesInternalInputs(Masks, Code, *It, Sig->Count))
      continue;
    const bool Void = !Sig->Result.Bytes;
    Pending.push_back({Entry, Sig->definition(), Void});
    const auto Id = static_cast<unsigned>(Pending.size());
    Nodes.try_emplace(Entry, Node{D->Unit, Id});
    Needed.insert(D->Unit);
    if (!Suffix.empty())
      Links.join(0, Id);
  }
  if (Pending.empty())
    return;

  // Use reached BLs only. A branch-shaped constant, an incomplete
  // extent or an instruction rewritten at boot cannot connect units.
  ExtentEvidence::Interval Remaining{E.Selectors, K.ReplacementRanges};
  ExtentWalk Walk;
  Walk.Record = true;
  for (const Symbol &B : Bodies) {
    const auto Caller = Nodes.find(B.Addr);
    if (Caller == Nodes.end() || !Needed.contains(Caller->second.Unit) ||
        B.Size < 8 || (B.Size & 3))
      continue;
    const auto I = Index.find(B.Addr);
    if (!I || !K.EmbeddedTextNames->fits(*I, B.Addr, B.Size))
      continue;
    const auto Limit = B.Addr + B.Size;
    Remaining.takeBefore(B.Addr);
    const auto Region = Remaining.takeBefore(Limit);
    if (!Region.Patches.empty() || dataPatchIn(DataPatches, B.Addr, Limit))
      continue;
    const auto *Code = fileBytes(E.Image, B.Addr, B.Size, true);
    if (!Code)
      continue;
    const auto Other = [&](va_t Target) -> std::optional<unsigned> {
      const auto It = Nodes.find(Target);
      if (It == Nodes.end() || It->second.Unit != Caller->second.Unit)
        return {};
      const auto Id = It->second.Id;
      if (Id && !Pending[Id - 1].ResultObserved)
        return Id;
      if (Links.findLeader(Id) != Links.findLeader(Caller->second.Id))
        return Id;
      return {};
    };
    // Most bodies have no call to another candidate. A word match
    // only schedules the full reachability check.
    bool Potential = false;
    for (size_t Off = 0; Off < B.Size; Off += 4) {
      const auto Word = readLE<uint32_t>(Code + Off);
      if (branch::A64BranchLink.matches(Word)) {
        const auto Target = branch::a64BranchTarget(Word, B.Addr + Off);
        if (Target && Other(*Target)) {
          Potential = true;
          break;
        }
      }
    }
    if (!Potential)
      continue;
    Walk.Direct.clear();
    if (checkCaller(E, Region, B, *I, Limit, false, Walk) != B.Size)
      continue;
    for (const auto &Call : Walk.Direct) {
      if (Call.Target == InvalidVA)
        continue;
      const auto Id = Other(Call.Target);
      if (!Id)
        continue;
      Links.join(Caller->second.Id, *Id);
      // When all callers discard a static function's result, the
      // compiler may have removed the computation of x0 entirely.
      // Require a read on a reached fallthrough from an actual BL.
      if (*Id && !Pending[*Id - 1].ResultObserved &&
          Call.Offset <= B.Size - 8 && !E.NoReturn.contains(Call.Target) &&
          readsDirectResult(Masks, Code + Call.Offset + 4,
                            B.Addr + Call.Offset + 4))
        Pending[*Id - 1].ResultObserved = true;
    }
  }
  const auto Bound = Links.findLeader(0);
  for (size_t I = 0; I < Pending.size(); ++I) {
    auto &[Entry, Sig, ResultObserved] = Pending[I];
    if (ResultObserved && Links.findLeader(I + 1) == Bound)
      Declarations.try_emplace(Entry, ModulePrototype{0, std::move(Sig)});
  }
}

// Only consider the target of an already verified, name-matched CFI
// slot. A shared local-linkage suffix can identify one translation unit
// after another function in that unit agrees with an image declaration.
// A disagreement in either direction invalidates the correspondence.
void collectSourceLocals(const ExtentEvidence &E, const TextLabels &Index,
                         llvm::ArrayRef<CFIGroup> Groups,
                         llvm::ArrayRef<Symbol> Bodies,
                         llvm::ArrayRef<std::pair<va_t, va_t>> Forwarders,
                         llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                         const llvm::DenseMap<va_t, size_t> &Published,
                         llvm::ArrayRef<SourceMatch> Matches,
                         RegisterMasks &Masks, ModuleTypes &Declarations) {
  using android12::SourceDefinition;
  struct UnitEvidence {
    unsigned Unit;
    bool Confirmed = false;
  };
  struct Candidate {
    size_t Position;
    llvm::StringRef Suffix;
    bool Declared;
  };
  const auto &Kernel = E.Kernel;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  std::vector<SourceEntry> Entries(Starts.size());
  auto B = Bodies.begin();
  const auto &Defs = Kernel.ScalarDefinitions;
  auto F = Defs.begin();
  for (size_t I = 0; I < Starts.size(); ++I) {
    const auto Entry = Starts[I];
    while (B != Bodies.end() && B->Addr < Entry)
      ++B;
    if (B != Bodies.end() && B->Addr == Entry)
      Entries[I].Body = &*B;
    while (F != Defs.end() && F->first < Entry)
      ++F;
    if (F != Defs.end() && F->first == Entry)
      Entries[I].Type = &F->second;
  }
  llvm::DenseMap<llvm::StringRef, UnitEvidence> BySuffix;
  llvm::DenseMap<unsigned, llvm::StringRef> ByUnit;
  llvm::DenseMap<const SourceDefinition *, Candidate> Pending;
  // Record every jump-slot target, including those with no declaration.
  // Only a recovered body has a name to match. Such bodies were appended
  // after proving the function start and excluding pre-existing symbols.
  std::vector<uint8_t> Indirect(Starts.size());
  for (const auto &[Slot, Entry] : Forwarders) {
    const auto I = Index.find(Entry);
    if (!I)
      continue;
    Indirect[*I] = 1;
    const auto *It = Entries[*I].Body;
    if (!It || !Kernel.LocalTextStarts[*I])
      continue;
    const llvm::StringRef Full = It->Name;
    const auto Name = unhashedName(Full, '$');
    if (Name.size() == Full.size())
      continue;
    const auto *Ref = android12::lookup(Name);
    if (!Ref || !Ref->Source)
      continue;
    const auto *D = &android12::SourceTypes[Ref->Source];
    if (D->Kind != SourceDefinition::Slot ||
        !Kernel.EmbeddedTextNames->localDefinition(*I, Full))
      continue;
    if (Kernel.RoutineABIs.contains(Entry))
      continue;
    const auto *Group = groupAt(Groups, Slot);
    if (!Group || Kernel.RoutineABIs.contains(Slot))
      continue;
    const auto Word = readLE<uint32_t>(E.Image.readVA(Slot, 4));
    if (Group->Stride != (Word == aarch64::kBTI_C ? 8u : 4u))
      continue;
    const auto Suffix = Full.drop_front(Name.size());
    auto &Unit =
        BySuffix.try_emplace(Suffix, UnitEvidence{D->Unit}).first->second;
    if (Unit.Unit != D->Unit)
      Unit.Unit = 0;
    auto &Other = ByUnit.try_emplace(D->Unit, Suffix).first->second;
    if (Other != Suffix)
      Other = {};
    const auto *Known = Entries[*I].Type;
    const bool Declared = Known != nullptr;
    if (Group->Signature && !Declared)
      continue;
    if (!Pending.try_emplace(D, Candidate{*I, Suffix, Declared}).second)
      Unit.Unit = 0;
    if (Declared) {
      if (matchesSourceType(D->Type, *Known))
        Unit.Confirmed = true;
      else
        Unit.Unit = 0;
    }
  }
  llvm::DenseMap<unsigned, llvm::StringRef> Units;
  llvm::DenseMap<va_t, unsigned> Anchors;
  for (const auto &[D, Match] : Pending) {
    const va_t Entry = Kernel.EmbeddedTextStarts[Match.Position];
    const auto Unit = BySuffix.lookup(Match.Suffix);
    if (!Unit.Confirmed || Unit.Unit != D->Unit ||
        ByUnit.lookup(D->Unit) != Match.Suffix)
      continue;
    if (Match.Declared) {
      Units.try_emplace(D->Unit, Match.Suffix);
      Anchors.try_emplace(Entry, D->Unit);
      continue;
    }
    if (Declarations.contains(Entry))
      continue;
    const auto *Code = fileBytes(E.Image, Entry, 4, true);
    if (!Code)
      continue;
    auto Sig = cfiSignature(D->Type);
    if (Sig &&
        !contradictsEntryTest(E.Image, Kernel, Match.Position,
                              readLE<uint32_t>(Code), Sig->Parameters.size()))
      Declarations.try_emplace(Entry, ModulePrototype{0, std::move(*Sig)});
  }
  collectInternalTypes(Entries, E, Index, Bodies, Indirect, DataPatches,
                       Published, Units, Anchors, Matches, Masks, Declarations);
}

void collectTraceTypes(const ExtentEvidence &E, const KernelSymbols &Symbols,
                       llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                       llvm::StringRef ReleaseName,
                       llvm::ArrayRef<Symbol> Bodies, bool MatchesConfig,
                       ModuleTypes &Declarations) {
  const auto &Image = E.Image;
  const auto &Kernel = E.Kernel;
  using android12::Tracepoints;
  if (ReleaseName != android12::Release || !Image.BytePatchRanges.empty() ||
      Image.IsRelocatable || !Symbols.LinkText)
    return;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  for (const auto &S : Bodies) {
    llvm::StringRef Event = S.Name;
    if (!S.IsFunc || !Event.consume_front("__traceiter_") ||
        Kernel.RoutineABIs.contains(S.Addr))
      continue;
    const auto It =
        llvm::lower_bound(Tracepoints, Event, [](const auto &T, auto Name) {
          return T.Event < Name;
        });
    if (It == std::end(Tracepoints) || It->Event != Event ||
        (It->RequiresConfig && !MatchesConfig))
      continue;
    const auto Pos = llvm::lower_bound(Starts, S.Addr);
    if (Pos == Starts.end() || *Pos != S.Addr)
      continue;
    const size_t Index = Pos - Starts.begin();
    if (!Kernel.EmbeddedTextNames->anyName(Index,
                                           [&](llvm::StringRef N, bool Global) {
                                             return Global && N == S.Name;
                                           }))
      continue;
    auto D = cfiSignature(It->Type);
    if (!D)
      continue;
    const bool Narrow = llvm::any_of(
        D->Parameters, [](const auto &P) { return P.Type.Bytes < 4; });
    auto Known = Declarations.find(S.Addr);
    if (Known != Declarations.end() &&
        (!Narrow || !sameScalarSignature(Known->second.Signature, *D)))
      continue;
    const auto Loop =
        traceFunctions(E, DataPatches, Index, *D, It->Bools, It->Restricted);
    if (!Loop ||
        !traceDescriptor(E, Symbols, DataPatches, Loop->List, Event, S.Addr))
      continue;
    // A CRC can establish a public signature without saying anything
    // about the indirect call. Keep that declaration and its identity.
    // Only the checked loop and matching descriptor type the callback.
    if (Known != Declarations.end()) {
      Known->second.TraceCall = Loop->Call;
      continue;
    }
    Declarations.try_emplace(
        S.Addr,
        ModulePrototype{0, std::move(*D), Narrow ? Loop->Call : InvalidVA});
  }
}
#endif

// A pre-existing size does not establish that a BL runs. Require
// every word to be reachable and both paths of any allowed selector
// to stay inside the same independently sized body.
bool closedCaller(const ExtentEvidence &E, const Symbol &Body,
                  ExtentEvidence::Sites Sites = {}) {
  Symbol Closed;
  Closed.Addr = Body.Addr;
  ExtentWalk Walk;
  refineExtent(E, {Sites, {}}, Closed, Body.Addr + Body.Size, ExtentEnd::Fixed,
               false, Walk);
  return Closed.Size == Body.Size;
}

// Kallsyms can include a literal pool in __primary_switch and the
// entire unlabelled EFI stub in __primary_switched. Check the linked
// handoff between the two before accepting either shorter span. This
// is a size correction only, after the caller and declaration proofs.
void boundBootTransfers(const ExtentEvidence &E,
                        llvm::MutableArrayRef<Symbol> Originals,
                        llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
  const auto &Image = E.Image;
  const auto &Kernel = E.Kernel;
  if (Image.IsRelocatable || !Kernel.LinkedTextBase)
    return;
  const auto Find = [&](llvm::StringRef Name, bool Local) -> Symbol * {
    Symbol *Body = nullptr;
    for (auto &S : Originals) {
      if (!S.IsFunc || S.Name != Name)
        continue;
      if (Body || !S.Size || S.Addr % 4 || S.Size % 4 ||
          S.Size > InvalidVA - S.Addr)
        return nullptr;
      Body = &S;
    }
    if (!Body)
      return nullptr;
    const auto &Starts = Kernel.EmbeddedTextStarts;
    const auto It = llvm::lower_bound(Starts, Body->Addr);
    if (It == Starts.end() || *It != Body->Addr)
      return nullptr;
    const auto I = It - Starts.begin();
    if (Kernel.EmbeddedTextNames->limit(I) < Body->Addr + Body->Size ||
        !Kernel.EmbeddedTextNames->anyName(
            I, [&](llvm::StringRef N, bool Global) {
              return N == Name && (Local ? Kernel.LocalTextStarts[I] : Global);
            }))
      return nullptr;
    return Body;
  };
  auto *Switch = Find("__primary_switch", true);
  auto *Switched = Find("__primary_switched", true);
  if (!Switch || !Switched || Switch->Addr >= Switched->Addr ||
      Switch->Size > Switched->Addr - Switch->Addr)
    return;

  const auto Close = [&](Symbol &Body, va_t End) {
    Symbol Prefix;
    Prefix.IsFunc = true;
    Prefix.Addr = Body.Addr;
    Prefix.Size = End - Body.Addr;
    if (!stableCaller(E, Prefix, DataPatches))
      return false;
    // No jump can bypass part of the three-instruction handoff.
    // Calls must not target the suffix being excluded either.
    const auto *Bytes = Image.readVA(Body.Addr, Prefix.Size);
    for (uint64_t I = 0; I < Prefix.Size - 12; I += 4) {
      const auto W = readLE<uint32_t>(Bytes + I);
      const auto Delta = branch::A64BranchOrLink.matches(W)
                             ? std::optional(branch::a64BranchDisplacement(W))
                             : kernelConditionalDisplacement(W);
      if (Delta) {
        const auto Target = Body.Addr + I + *Delta;
        if (Target > End - 12 && Target < Body.Addr + Body.Size)
          return false;
      }
    }
    ExtentWalk Walk;
    Prefix.Size = 0;
    refineExtent(E, {}, Prefix, End, ExtentEnd::CheckedTail, false, Walk);
    if (Prefix.Size != End - Body.Addr)
      return false;
    Body.Size = Prefix.Size;
    return true;
  };
  // LDR X8, =__primary_switched; ADRP X0, _text; BR X8. The
  // literal is in the suffix and contains a link-time address.
  const auto *Code = fileBytes(Image, Switch->Addr, Switch->Size, true);
  if (!Code)
    return;
  const auto Limit = Switch->Addr + Switch->Size;
  const auto Slide = Image.Base - *Kernel.LinkedTextBase;
  bool Linked = false;
  for (uint64_t I = 8; I < Switch->Size; I += 4) {
    if (readLE<uint32_t>(Code + I) != 0xd61f0100)
      continue;
    const auto PC = Switch->Addr + I;
    const auto Page = readLE<uint32_t>(Code + I - 4);
    const auto Load = readLE<uint32_t>(Code + I - 8);
    const auto Literal = aarch64::decodeLiteralLoad(Load, PC - 8);
    if ((Page & aarch64::kADRP_FixedBits) != aarch64::kADRP_Op ||
        aarch64::decodePCRelativeAddress(Page, PC - 4 - Slide) !=
            *Kernel.LinkedTextBase ||
        !Literal || Literal->Address < PC + 4 || Literal->Address > Limit - 8 ||
        (Literal->Address - Slide) % 8 ||
        aarch64::encodePointerLiteralLoad(8, PC - 8, Literal->Address) !=
            Load ||
        readLE<uint64_t>(Code + (Literal->Address - Switch->Addr)) !=
            Switched->Addr - Slide ||
        !stableCaller(E, *Switch, DataPatches) || !Close(*Switch, PC + 4))
      return;
    Linked = true;
    break;
  }
  if (!Linked)
    return;

  // The older continuation clears FP and LR before jumping directly
  // to start_kernel. Keep every path, including a possible early RET.
  const auto *Start = Find("start_kernel", false);
  if (!Start || !E.NoReturn.contains(Start->Addr))
    return;
  Code = fileBytes(Image, Switched->Addr, Switched->Size, true);
  if (!Code)
    return;
  for (uint64_t I = 8; I + 4 < Switched->Size; I += 4) {
    const auto Word = readLE<uint32_t>(Code + I);
    const auto PC = Switched->Addr + I;
    if (branch::A64Branch.matches(Word) &&
        branch::a64BranchTarget(Word, PC) == Start->Addr &&
        readLE<uint32_t>(Code + I - 8) == 0xd280001d &&
        readLE<uint32_t>(Code + I - 4) == 0xd280001e) {
      Close(*Switched, PC + 4);
      return;
    }
  }
}

// Static keys and one-word NOP/B alternatives have just two paths
// through the same stored instructions. Keep both pads immutable.
// A call, callback with unknown control or longer replacement cannot
// serve as this kind of selector. The walk checks both destinations.
bool interiorSelectors(const AArch64LinuxKernelMetadata &Kernel,
                       ExtentEvidence::Sites Sites, va_t Start) {
  if (Sites.empty())
    return true;
  if (Sites.front().Site <= Start)
    return false;
  const auto &Alts = Kernel.Alternatives;
  auto It = llvm::lower_bound(
      Alts, Sites.front().Site,
      [](const auto &Alt, va_t Site) { return Alt.Site < Site; });
  for (; It != Alts.end() && It->Site <= Sites.back().Site; ++It)
    if (It->Size != 4 || It->DirectTarget == InvalidVA)
      return false;
  return true;
}

// With inline KCFI checks, one word can separate a closed body
// from the next entry. Only adjust lengths. Never use a gap to mark
// data, recover a type identifier or establish a name or call target.
// A possible conditional instruction needs either matching witnesses
// or corroborating calls to two separately named entries.
class BoundaryGaps {
  enum class Pair { None, BothPads, DeclaredNext };
  struct Candidate {
    size_t SymbolIndex;
    uint32_t Word;
    // Zero when the proof is independent of a FUNC record.
    uint32_t FunctionID;
    bool Global;
    bool Independent;
    bool CallBefore;
    bool CallAfter;
    Pair Paired;
    va_t Tail;
  };

  struct Group {
    BTFWitnesses Members;
    bool PublicPair = true;

    bool enough() const {
      return !Members.Conflict && Members.Count >= (PublicPair ? 2u : 3u);
    }
  };
  llvm::DenseMap<va_t, Candidate> Pending;

  // Keep every system instruction and every possible exception or
  // register transfer. A reserved encoding alone proves nothing.
  static bool possibleSystemOrTransfer(uint32_t Word) {
    if (aarch64::isBranchRegisterGroup(Word))
      return (Word & 0x001f0000u) == 0x001f0000u; // op2 == 11111
    if ((Word >> 24) == 0xd4)
      return (Word & 0x1cu) == 0; // exception generation, op2 == 000
    if ((Word >> 24) == 0x55)
      return (Word & 0x1fu) == 0x1fu; // includes FEAT_PAuth_LR returns
    return (Word >> 24) == 0xd5;
  }

  // An independent caller can corroborate a missing landing pad or
  // an ordered pair of definitions. The call must be in a separate,
  // already closed body. Do not chain proofs through pending lengths.
  static bool directCall(const ExtentEvidence &E, const Symbol &Caller,
                         llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                         va_t Site, va_t Target) {
    const auto *Bytes = fileBytes(E.Image, Site, 4, true);
    if (!Bytes)
      return false;
    const auto W = readLE<uint32_t>(Bytes);
    if (!branch::A64BranchLink.matches(W) ||
        branch::a64BranchTarget(W, Site) != Target)
      return false;
    // Both the entry and the BL must survive every replacement.
    // Interior thread-pointer reads and simple branch selectors can
    // still leave this call reachable in an independently closed body.
    ExtentEvidence::Sites Sites;
    return Caller.Addr != Target && Site - Caller.Addr < Caller.Size &&
           stableCaller(E, Caller, E.GapData, &Sites) &&
           !dataPatchIn(DataPatches, Caller.Addr, Caller.Addr + 4) &&
           !dataPatchIn(DataPatches, Site, Site + 4) &&
           interiorSelectors(E.Kernel, Sites, Caller.Addr) &&
           llvm::none_of(
               Sites, [&](const auto &P) { return P.Site == Site; }) &&
           closedCaller(E, Caller, Sites);
  }

  // A direct branch after a matching PAC/AUT pair can be a tail
  // call. Require an independent call pad outside both entries and
  // check its function ownership after processing forward labels.
  static va_t
  authenticatedTail(const ExtentEvidence &E, va_t Start, va_t End,
                    llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
    if (End - Start < 12)
      return InvalidVA;
    const auto *Body = fileBytes(E.Image, Start, End - Start, true);
    if (!Body)
      return InvalidVA;
    const auto First = readLE<uint32_t>(Body);
    const auto Last = readLE<uint32_t>(Body + (End - Start) - 4);
    // PACIASP / PACIBSP and AUTIASP / AUTIBSP differ in bit 7.
    if (!AArch64SignLR.matches(First) || !branch::A64Branch.matches(Last) ||
        readLE<uint32_t>(Body + (End - Start) - 8) != (First | 0x80u) ||
        E.RuntimeTargets.contains(End - 4))
      return InvalidVA;
    const auto To = branch::a64BranchTarget(Last, End - 4);
    if (!To || (*To >= Start && *To <= End + 4) ||
        !E.Kernel.hasEmbeddedTextStart(*To))
      return InvalidVA;
    const auto *Pad = fileBytes(E.Image, *To, 4, true);
    const auto &Alts = E.Kernel.Alternatives;
    const auto I = llvm::upper_bound(Alts, *To, [](va_t PC, const auto &A) {
      return PC < A.continuation();
    });
    if (!Pad || !callPad(readLE<uint32_t>(Pad)) ||
        (I != Alts.end() && I->Site <= *To) ||
        E.Image.DataInCode.contains(*To) ||
        E.Image.hasUnappliedCodeRelocation(*To, 4) ||
        dataPatchIn(DataPatches, *To, *To + 4) ||
        dataPatchIn(DataPatches, Start, End))
      return InvalidVA;
    return *To;
  }

public:
  void consider(const ExtentEvidence &E, const ExtentEvidence::Interval &Region,
                llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                const DefinitionIndex &Definitions, size_t Index,
                size_t Previous, bool NextPatched) {
    const auto &Image = E.Image;
    const auto &Prior = Image.Symbols[Previous];
    const auto Entry = E.Kernel.EmbeddedTextStarts[Index];
    if (E.IDs.empty() || Image.IsRelocatable || Entry - Prior.Addr < 8 ||
        (Prior.Size && Prior.Size != Entry - Prior.Addr) ||
        !Region.Storage.empty() ||
        (!Region.Patches.empty() && Region.Patches.back().Site >= Entry - 4))
      return;
    const auto [Name, Global, Direct, NVHEPair, ID] =
        Definitions.Entries[Index];
    const auto At = Entry - 4;
    if ((!Name.empty() && !Global && !E.Kernel.LocalTextStarts[Index]) ||
        E.reserved(At, Region) || Image.DataInCode.contains(At))
      return;
    const auto *Bytes = fileBytes(Image, At, 8, true);
    if (!Bytes)
      return;
    const auto Word = readLE<uint32_t>(Bytes);
    const bool Transfer = aarch64::isBranchOrSystem(Word);
    uint32_t FunctionID = 0;
    if (!Transfer) {
      if (!Name.empty() || (Word >> 16) == 0 || isAArch64BlockEndWord(Word))
        return;
    } else {
      if (possibleSystemOrTransfer(Word))
        return;
      if (branch::A64BranchOrLink.matches(Word)) {
        if (!unmappedTransfer(Image, At, Word))
          return;
      } else if (ID && types::btfScalarDefinitionByID(*Definitions.Types, ID, 8,
                                                      !Global))
        FunctionID = ID;
    }
    const auto Delta = kernelConditionalDisplacement(Word);
    const auto First = readLE<uint32_t>(Bytes + 4);
    bool Independent =
        !NextPatched && interiorSelectors(E.Kernel, Region.Patches, Prior.Addr);
    bool CallBefore = false, CallAfter = false;
    Pair Paired = Pair::None;
    if (Delta) {
      const auto Target = At + *Delta;
      if ((Target >= Prior.Addr && Target <= Entry) ||
          Definitions.ByAddress.find(Target)) {
        // A nine-bit displacement can collide with nearby code even
        // for a repeated type word. Never accept it as a singleton.
        if (!isShortCompareBranch(Word))
          return;
        Independent = false;
      }
    }
    if (Independent) {
      const auto &Left = Definitions.Entries[Index - 1];
      const bool Globals = Global && Left.Global && Left.Name == Prior.Name;
      const bool Pads = namedCallPads(E, Index, First);
      const bool ValidCondition =
          !Delta ||
          (branch::A64ConditionalBranch.matches(Word) ? (Word & 14) != 14
                                                      : (Word & 31) != 31);
      // A direct-call entry can lack its pad. Require an ordinary
      // instruction there, the other pad and an unpatched body.
      const auto OnePad = [&] {
        const auto *Code = fileBytes(Image, Prior.Addr, 4, true);
        if (!Code || !Region.Patches.empty())
          return false;
        const auto Head = readLE<uint32_t>(Code);
        return callPad(Head) != callPad(First) &&
               !aarch64::isBranchOrSystem(callPad(Head) ? First : Head);
      };
      // Without an independent declaration for each endpoint the
      // two call pads need separate direct calls. A mapped transfer,
      // system instruction or ambiguous label cannot be a gap.
      if (Transfer && Pads && ValidCondition)
        Paired = Pair::BothPads;
      // A local and the following declared global can have just one
      // pad when both are called directly. Keep the declaration and
      // the two independent calls mandatory.
      if (Transfer && !Pads && FunctionID && Global && ValidCondition &&
          E.Kernel.LocalTextStarts[Index - 1] && OnePad())
        Paired = Pair::DeclaredNext;
      if (!FunctionID && Transfer) {
        Independent = false;
      } else if (Delta) {
        // Require a call to the second global. With both landing pads
        // and adjacent FUNC records in text order that call suffices.
        Independent = Globals && ValidCondition && (Pads || OnePad());
        if (Independent) {
          CallAfter = true;
          CallBefore = !Pads || !types::btfAdjacentDefinitions(
                                    *Definitions.Types, Left.ID, ID);
        }
      } else if (!Pads) {
        const auto *Body = fileBytes(Image, Prior.Addr, 4, true);
        if (Globals && Region.Patches.empty() && Body &&
            callPad(readLE<uint32_t>(Body)) != callPad(First)) {
          CallBefore = callPad(First);
          CallAfter = !CallBefore;
        } else {
          Independent = false;
        }
      }
    }
    const bool Stable = !markedDataIn(Image, Prior.Addr, At) &&
                        !dataPatchIn(E.Unresolved, Prior.Addr, Entry + 4) &&
                        !dataPatchIn(DataPatches, Entry, Entry + 4) &&
                        !Image.hasUnappliedCodeRelocation(Entry, 4);
    Independent &= Stable;
    if (!Stable)
      Paired = Pair::None;
    if (!FunctionID && !Independent && Paired == Pair::None)
      return;
    if (E.IDs.contains(Word) ||
        Image.hasUnappliedCodeRelocation(Prior.Addr, Entry - Prior.Addr) ||
        dataPatchIn(E.GapData, Prior.Addr, Entry) ||
        dataPatchIn(DataPatches, Prior.Addr, Prior.Addr + 4) ||
        dataPatchIn(DataPatches, At, Entry))
      return;
    // Re-prove the preceding body, including both arms of each internal
    // selector. Its site and target must stay within the shorter extent.
    // No proof for a previously published span can be reused here.
    Symbol Closed;
    Closed.Addr = Prior.Addr;
    ExtentWalk Scratch;
    va_t Tail = InvalidVA;
    if (!FunctionID) {
      refineExtent(E, Region, Closed, At, ExtentEnd::Fixed, false, Scratch);
      if (!Closed.Size && Region.Patches.empty()) {
        Tail = authenticatedTail(E, Prior.Addr, At, DataPatches);
        if (Tail != InvalidVA)
          refineExtent(E, Region, Closed, At, ExtentEnd::CheckedTail, false,
                       Scratch);
      }
    } else {
      refineExtent(E, Region, Closed, Entry, ExtentEnd::Preamble, false,
                   Scratch);
    }
    if (Closed.Size == At - Prior.Addr)
      Pending.try_emplace(At, Candidate{Previous, Word, FunctionID, Global,
                                        Independent, CallBefore, CallAfter,
                                        Paired, Tail});
  }

  void apply(BinaryImage &Image, const ExtentEvidence &E,
             const DefinitionIndex &Definitions, size_t OriginalCount,
             const llvm::DenseMap<va_t, size_t> &Published,
             AlternativeSymbolRange AlternativeSymbols,
             llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
    if (Pending.empty())
      return;
    const auto &Kernel = E.Kernel;
    const auto &Defs = Kernel.ScalarDefinitions;
    const auto Accepted = [&](va_t Address) {
      const auto It =
          llvm::lower_bound(Defs, Address, [](const auto &D, va_t Entry) {
            return D.first < Entry;
          });
      return It != Defs.end() && It->first == Address;
    };
    llvm::DenseMap<uint64_t, Group> Groups;
    for (auto &[At, C] : Pending) {
      if (!C.FunctionID)
        continue;
      auto &G = Groups[C.Word];
      G.Members.observe(*Definitions.Types, C.FunctionID);
      // Two independent strong globals can suffice when each has a
      // separately accepted declaration. Require three in every other
      // case, including when a later edge removes one of three.
      G.PublicPair &= C.Global && G.Members.Count <= 2;
      if (G.PublicPair || C.Independent) {
        const bool Typed = Accepted(At + 4);
        G.PublicPair &= Typed;
        C.Independent &= Typed;
        if (C.Independent && (C.CallBefore || C.CallAfter))
          C.Independent = Accepted(Image.Symbols[C.SymbolIndex].Addr);
      }
    }
    // A public pair must account for every occurrence at a text
    // boundary. A third, ambiguous name cannot disappear by filtering.
    if (llvm::any_of(Groups, [](const auto &P) {
          return P.second.PublicPair && P.second.enough();
        })) {
      for (va_t Entry : Kernel.EmbeddedTextStarts) {
        if (Entry < 4)
          continue;
        const auto *Bytes = fileBytes(Image, Entry - 4, 4, true);
        if (!Bytes)
          continue;
        const auto Word = readLE<uint32_t>(Bytes);
        if (!aarch64::isBranchOrSystem(Word))
          continue;
        const auto It = Groups.find(Word);
        if (It == Groups.end() || !It->second.PublicPair)
          continue;
        // An untyped site can await two independent callers without
        // contributing a declaration to this group.
        const auto Member = Pending.find(Entry - 4);
        if (Member == Pending.end() || !Member->second.FunctionID)
          It->second.PublicPair = false;
      }
    }
    const auto Recovered =
        llvm::ArrayRef(Image.Symbols).drop_front(OriginalCount);
    const auto CallerAt = [&](va_t Site) -> const Symbol * {
      const auto Next =
          llvm::upper_bound(Recovered, Site, [](va_t At, const Symbol &S) {
            return At < S.Addr;
          });
      if (Next != Recovered.begin()) {
        const auto &S = *std::prev(Next);
        if (Site - S.Addr < S.Size)
          return &S;
      }
      // Some alternative owners already had a tentative size. Require
      // a direct global definition at the sole preceding text label,
      // extending to the next label or a checked preamble. The same
      // independent walk must still prove every word and both arms.
      if (AlternativeSymbols.Begin == AlternativeSymbols.End)
        return nullptr;
      const auto &Starts = Kernel.EmbeddedTextStarts;
      const auto After = llvm::upper_bound(Starts, Site);
      if (After == Starts.begin() || After == Starts.end())
        return nullptr;
      const size_t I = After - Starts.begin() - 1;
      const auto &D = Definitions.Entries[I];
      if (!D.Global || !D.Direct ||
          Kernel.EmbeddedTextNames->limit(I) != *After)
        return nullptr;
      const auto Prior = Published.find(Starts[I]);
      if (Prior == Published.end() ||
          !AlternativeSymbols.contains(Prior->second))
        return nullptr;
      const auto &S = Image.Symbols[Prior->second];
      if (S.Name != D.Name || S.Size > *After - S.Addr)
        return nullptr;
      const auto End = S.Addr + S.Size;
      if (End != *After &&
          (*After - End != 4 || !Image.DataInCode.contains(End)))
        return nullptr;
      return &S;
    };
    BranchTargetFilter Targets;
    llvm::DenseSet<va_t> Missing;
    for (auto &[At, C] : Pending) {
      if (!C.Independent &&
          (C.Paired == Pair::BothPads ||
           (C.Paired == Pair::DeclaredNext && Accepted(At + 4))))
        C.Independent = C.CallBefore = C.CallAfter = true;
      if (C.Independent ||
          (C.FunctionID && Groups.find(C.Word)->second.enough()))
        Targets.include(At);
      if (C.Tail != InvalidVA)
        Targets.include(At - 4);
      if (C.Independent && C.CallBefore)
        Missing.insert(Image.Symbols[C.SymbolIndex].Addr);
      if (C.Independent && C.CallAfter)
        Missing.insert(At + 4);
    }
    for (va_t Address : Missing)
      Targets.include(Address);
    // A direct edge from any executable mapping, including an otherwise
    // unrecognized function, excludes that word as evidence.
    for (const auto &Seg : Image.Segments) {
      if (!Seg.isExecutable() || Seg.VA % 4)
        continue;
      const auto Size = std::min<uint64_t>(Seg.FileSz, Seg.Data.size());
      Targets.visit(
          {Seg.Data.data(), size_t(Size)}, Seg.VA, [&](va_t Site, va_t Target) {
            if (Missing.contains(Target)) {
              const auto *Caller = CallerAt(Site);
              if (Caller && directCall(E, *Caller, DataPatches, Site, Target))
                Missing.erase(Target);
            }
            // An incoming edge to the branch bypasses authentication.
            if (auto Tail = Pending.find(Target + 4);
                Tail != Pending.end() && Tail->second.Tail != InvalidVA)
              Pending.erase(Tail);
            auto It = Pending.find(Target);
            if (It == Pending.end())
              return;
            if (It->second.FunctionID != 0) {
              auto &G = Groups.find(It->second.Word)->second.Members;
              if (!G.Conflict)
                --G.Count;
            }
            Pending.erase(It);
          });
    }
    for (const auto &[At, C] : Pending) {
      auto &S = Image.Symbols[C.SymbolIndex];
      if (C.Tail != InvalidVA && !Kernel.hasEmbeddedFunctionStart(C.Tail))
        continue;
      if ((C.Independent && (!C.CallBefore || !Missing.contains(S.Addr)) &&
           (!C.CallAfter || !Missing.contains(At + 4))) ||
          (C.FunctionID != 0 && Groups.find(C.Word)->second.enough()))
        S.Size = At - S.Addr;
    }
  }
};

// The W and X spellings kill the same argument or saved register.
std::optional<unsigned> registerNumber(unsigned Reg) {
  if (Reg >= AARCH64_REG_X0 && Reg <= AARCH64_REG_X28)
    return Reg - AARCH64_REG_X0;
  if (Reg >= AARCH64_REG_W0 && Reg <= AARCH64_REG_W28)
    return Reg - AARCH64_REG_W0;
  return std::nullopt;
}

// The GPR read and write sets of a decoded AArch64 word do not depend
// on its PC. Share only these masks, never a transfer target, address or
// decoder detail. A collision requires a full decode at the current PC.
class RegisterMasks {
  RegisterDecoder Decoder;
  struct Entry {
    uint32_t Key = 0, Reads = 0, Writes = 0;
  };
  static constexpr unsigned SlotBits = limits::loader::kKernelRegisterCacheBits;
  std::vector<Entry> Slots;

  // The offset, address or literal in these forms changes neither
  // validity nor the tracked GPR operands. Keep the opcode, register
  // fields, widths, shift selector and addressing mode. The visitor
  // still sees the original word, even on a cache hit.
  static uint32_t key(uint32_t Word) {
    if ((Word & 0x3f800000u) == 0x39000000u || // STR/LDR, unsigned offset
        (Word & 0x1f800000u) == 0x11000000u)   // ADD/SUB immediate
      return Word & ~branch::A64AddImm12.mask();
    if ((Word & aarch64::kADRP_Mask) == aarch64::kADRP_Op ||
        (Word & aarch64::kADRP_Mask) == aarch64::kADR_Op)
      return Word & aarch64::kADRP_FixedBits;
    if (branch::A64BranchOrLink.matches(Word))
      return Word & ~branch::A64BranchOffset.mask();
    if (branch::A64ConditionalBranch.matches(Word) ||
        branch::A64CompareBranch.matches(Word))
      return Word & ~branch::A64ConditionalBranchOffset.mask();
    if (branch::A64TestBranch.matches(Word))
      return Word & ~branch::A64TestBranchOffset.mask();
    if ((Word & 0x3f800000u) == 0x12800000u) // MOVN/MOVZ
      return Word & ~0x001fffe0u;
    if ((Word & 0x7f800000u) == 0x29000000u) // STP/LDP, signed offset
      return Word & ~0x003f8000u;
    return Word;
  }

public:
  static uint32_t mask(llvm::ArrayRef<uint16_t> Regs) {
    uint32_t Bits = 0;
    for (auto R : Regs)
      if (const auto N = registerNumber(R))
        Bits |= 1u << *N;
    return Bits;
  }

  template <class Visitor>
  bool visit(const uint8_t *Code, va_t Begin, size_t Size, Visitor Visit) {
    if (Slots.empty())
      Slots.resize(1u << SlotBits);
    for (size_t Offset = 0; Offset < Size; Offset += 4) {
      const auto Word = readLE<uint32_t>(Code + Offset);
      const auto Key = key(Word);
      auto &Slot = Slots[(Key * 0x9e3779b9u) >> (32 - SlotBits)];
      if ((!Key || Slot.Key != Key) &&
          !Decoder.visit(
              Code + Offset, Begin + Offset, 4,
              [&](uint32_t, const cs_insn *, auto Reads, auto Writes) {
                Slot = {Key, mask(Reads), mask(Writes)};
                return true;
              }))
        return false;
      if (!Visit(Word, Offset, Slot.Reads, Slot.Writes))
        return false;
    }
    return true;
  }
};

#if defined(NEVERD_ANDROID12_GKI_BUILD)
bool readsDirectResult(RegisterMasks &Masks, const uint8_t *Code, va_t Site) {
  return Masks.visit(Code, Site, branch::A64InstructionBytes,
                     [](uint32_t, size_t, uint32_t Reads, uint32_t Writes) {
                       return (Reads & 1u) && !(Writes & 1u);
                     });
}

// A local definition may have been specialized to fewer registers than
// the source declares. Require a read of every proposed input in the
// straight-line entry sequence, before any write to that register.
bool matchesInternalInputs(RegisterMasks &Masks, const uint8_t *Code,
                           const Symbol &Body, unsigned Count) {
  if (!Count || Count > 8)
    return false;
  constexpr size_t Budget = limits::loader::kKernelEntryArgumentInstructions *
                            branch::A64InstructionBytes;
  const uint32_t Declared = (1u << Count) - 1;
  uint32_t Live = 0xff, Seen = 0;
  for (size_t Off = 0; Off < std::min<uint64_t>(Budget, Body.Size); Off += 4) {
    const auto W = readLE<uint32_t>(Code + Off);
    if (isFunctionEntryMarkerWordAArch64(W) || W == aarch64::kBTI_JC ||
        W == aarch64::kNop)
      continue;
    const bool Ends = aarch64::isBranchOrSystem(W);
    if (Ends && !branch::a64ConditionalBranchDisplacement(W))
      break;
    if (!Masks.visit(Code + Off, Body.Addr + Off, 4,
                     [&](uint32_t, size_t, uint32_t Reads, uint32_t Writes) {
                       Seen |= Live & Reads;
                       Live &= ~Writes;
                       return !(Seen & ~Declared) &&
                              !(Declared & ~(Seen | Live));
                     }))
      return false;
    if (Ends)
      break;
  }
  return Seen == Declared;
}
#endif

// MOV Xd,Xm (ORR Xd,XZR,Xm) preserves the entire pointer. A W
// register move clears the upper half and cannot serve as evidence.
bool pointerCopy(uint32_t Word) { return (Word & 0xffe0ffe0) == 0xaa0003e0; }

// A BL may receive an entry argument directly or via x19..x28. The extent
// walk has already proved all the direct edges local and all words
// reachable. Intersect at forward joins. At loop headers discard all
// facts rather than assuming a value survives a trip around the loop.
struct ReceiverSite {
  size_t Offset;
  size_t Index;
  types::BTFRecordArguments Arguments;
};

void checkReceiverFlow(RegisterMasks &Masks, const ExtentEvidence &E,
                       const uint8_t *Code, const DefinitionIndex &Definitions,
                       const Symbol &S, llvm::ArrayRef<ReceiverSite> Calls,
                       unsigned Parameter, std::vector<size_t> &Targets) {
  // Bit N denotes a register that still holds this one entry argument.
  const uint32_t Argument = 1u << Parameter;
  constexpr uint32_t Unseen = UINT32_MAX;
  while (!Calls.empty() && !Calls.back().Arguments.Destinations[Parameter])
    Calls = Calls.drop_back();
  if (Calls.empty())
    return;
  const auto PublicCall = [&](va_t Target) {
    const auto It = Definitions.ByAddress.find(Target);
    return It && Definitions.Entries[*It].Global &&
           !E.Kernel.RoutineABIs.contains(Target);
  };
  const size_t Last = Calls.back().Offset;
  llvm::SmallVector<uint32_t, 64> Incoming(Last / 4 + 1, Unseen);
  for (size_t Offset = 0; Offset < S.Size; Offset += 4) {
    const auto Word = readLE<uint32_t>(Code + Offset);
    if (!aarch64::isBranchOrSystem(Word))
      continue;
    auto Delta = branch::a64ConditionalBranchDisplacement(Word);
    if (branch::A64Branch.matches(Word))
      Delta = branch::a64BranchDisplacement(Word);
    if (Delta && *Delta <= 0 && Offset + *Delta <= Last)
      Incoming[(Offset + *Delta) / 4] = 0;
  }
  uint32_t Live = Argument;
  const auto Advance = [&](uint32_t Word, size_t Offset, uint32_t Writes) {
    auto &In = Incoming[Offset / 4];
    Live &= In;
    In = Live;
    if (Live == Unseen)
      return;
    if (branch::A64BranchLink.matches(Word)) {
      // Across an ordinary AAPCS64 call keep only saved registers.
      const auto Dest = branch::a64BranchTarget(Word, S.Addr + Offset);
      if (E.stops(Word, S.Addr + Offset))
        Live = Unseen;
      else {
        Live &= ~0xffu;
        if (Live && (!Dest || !PublicCall(*Dest)))
          Live = 0;
      }
      return;
    }
    const bool Jump = branch::A64Branch.matches(Word);
    auto Delta = branch::a64ConditionalBranchDisplacement(Word);
    if (Jump)
      Delta = branch::a64BranchDisplacement(Word);
    if (Delta) {
      if (*Delta > 0 && Offset + *Delta <= Last)
        Incoming[(Offset + *Delta) / 4] &= Live;
      if (Jump)
        Live = Unseen;
      return;
    }
    if (E.stops(Word, S.Addr + Offset))
      Live = Unseen;
    else if (aarch64::isBranchOrSystem(Word) &&
             !isFunctionEntryMarkerWordAArch64(Word) &&
             Word != aarch64::kBTI_JC && Word != aarch64::kNop)
      Live = 0;
    else {
      const uint32_t Before = Live;
      Live &= ~Writes;
      if (pointerCopy(Word)) {
        const unsigned From = (Word >> 16) & 31, To = Word & 31;
        // Follow only 64-bit copies between argument or saved registers.
        // The destination still has to be live on every incoming path.
        if ((To < 8 || (To >= 19 && To <= 28)) && (Before & (1u << From)))
          Live |= 1u << To;
      }
    }
  };
  const auto Reaches = [&](const ReceiverSite &Call) {
    const auto In = Incoming[Call.Offset / 4];
    return In != Unseen && (In & Call.Arguments.Destinations[Parameter]);
  };
  // First assume no intervening ordinary instruction kills a value.
  // This overestimates the live set at every instruction. Keep these
  // masks as upper bounds while checking actual register writes. Only
  // this second pass can authenticate an argument at a call.
  for (size_t Offset = 0; Offset <= Last; Offset += 4)
    Advance(readLE<uint32_t>(Code + Offset), Offset, 0);
  while (!Calls.empty() && !Reaches(Calls.back()))
    Calls = Calls.drop_back();
  if (Calls.empty())
    return;
  Live = Argument;
  if (!Masks.visit(
          Code, S.Addr, Calls.back().Offset + 4,
          [&](uint32_t Word, size_t Offset, uint32_t, uint32_t Writes) {
            Advance(Word, Offset, Writes);
            return true;
          }))
    return;
  for (const auto &Call : Calls)
    if (Reaches(Call))
      Targets.push_back(Call.Index);
}

struct LocalCall {
  size_t CallerSymbol, TargetIndex;
};

// A static FUNC can describe a different translation unit's function of
// the same name, even when only one copy remains in the Image. Require a
// closed, independently declared public caller passing one of its own arguments
// unchanged to the local entry. Both BTF parameters must point to the
// same named struct. A copy between positions also needs a matching
// parameter name and a proven full-width register move.
void collectPublicCalls(RegisterMasks &Masks, const ExtentEvidence &E,
                        const DefinitionIndex &Definitions, const Symbol &S,
                        size_t Index, ExtentEvidence::Sites Sites,
                        llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                        size_t SymbolIndex, llvm::ArrayRef<DirectSite> Direct,
                        std::vector<LocalCall> &LocalCalls,
                        std::vector<size_t> &Targets) {
  const auto &Kernel = E.Kernel;
  const auto &Defs = Kernel.ScalarDefinitions;
  const auto &Binding = Definitions.Entries[Index];
  if (!S.Size || Direct.empty() || !Binding.Global)
    return;
  const bool Receivers =
      !Defs.empty() && Defs.back().first == S.Addr &&
      llvm::any_of(Defs.back().second.Parameters,
                   [](const auto &P) { return P.Type.Pointer; });
  const bool Witness =
      Binding.Direct && Sites.empty() && S.Name == Binding.Name;
  if (!Receivers && !Witness)
    return;
  const auto *Code = fileBytes(E.Image, S.Addr, S.Size, true);
  if (!Code)
    return;
  llvm::SmallVector<ReceiverSite, 2> Calls;
  uint32_t Positions = 0;
  // Visits follow control flow. Test for the first transfer in memory
  // order only if a matching record actually reaches this entry.
  size_t Initial = 0;
  for (const auto &[Offset, Dest] : Direct) {
    if (Dest == InvalidVA ||
        !(E.CallHints[E.bucket(Dest)] & ExtentEvidence::MayLocal))
      continue;
    const auto It = Definitions.ByAddress.find(Dest);
    if (!It)
      continue;
    const size_t I = *It;
    const auto Name = Definitions.Entries[I].Name;
    if (!Kernel.LocalTextStarts[I] || Name.empty() || isSyscallWrapper(Name) ||
        Name.contains('.') || Name.contains('$'))
      continue;
    if (Witness)
      LocalCalls.push_back({SymbolIndex, I});
    if (!Receivers)
      continue;
    const auto Shared =
        types::btfSharedRecordArguments(*Definitions.Types, S.Name, Name);
    if (!Shared.Same && !Shared.Moved)
      continue;
    while (Initial < Offset) {
      const auto W = readLE<uint32_t>(Code + Initial);
      if (aarch64::isBranchOrSystem(W) &&
          !isFunctionEntryMarkerWordAArch64(W) && W != aarch64::kBTI_JC &&
          W != aarch64::kNop)
        break;
      Initial += 4;
    }
    const bool First = Initial == Offset;
    if (!First && !Sites.empty())
      continue;
    const auto PC = S.Addr + Offset;
    auto Untouched = Shared.Same;
    if (First && Untouched && (Sites.empty() || Sites.front().Site > PC) &&
        !dataPatchIn(DataPatches, S.Addr, PC + 4) &&
        (!Offset ||
         Masks.visit(Code, S.Addr, Offset,
                     [&](uint32_t, size_t, uint32_t, uint32_t Writes) {
                       Untouched &= ~Writes;
                       return Untouched != 0;
                     })))
      Targets.push_back(I);
    else if (!First || Shared.Moved) {
      Calls.push_back({Offset, I, Shared});
      Positions |= Shared.Same | Shared.Moved;
    }
  }
  if (Calls.empty() || !Sites.empty() ||
      dataPatchIn(DataPatches, S.Addr, S.Addr + S.Size))
    return;
  if (Calls.size() > 1)
    llvm::sort(Calls, [](const auto &A, const auto &B) {
      return A.Offset < B.Offset;
    });
  for (; Positions; Positions &= Positions - 1)
    checkReceiverFlow(Masks, E, Code, Definitions, S, Calls,
                      std::countr_zero(Positions), Targets);
}

// A local name can belong to another translation unit, even when both
// tables contain it just once. Check observed inputs against the entire
// declaration and require a matching record access, forwarded result
// or a record argument passed to a public callee. A void function with
// no arguments needs a separate check of the paths to its returns.
struct LocalDefinition {
  size_t Index, SymbolIndex;
  std::optional<size_t> Callee;
  // Bytes up to the first transfer and through any inspected fallthrough.
  size_t Prefix, MemberEnd;
  // A closed local with a stable body can pass an entry record pointer
  // to a public callee. A nonzero end includes the first guard's
  // fallthrough even when there is no candidate member access there.
  size_t CallInputEnd;
  bool Direct, FirstCall, VoidNoArgs;
  bool LeftGlobal, RightGlobal, CheckVoidExits;
  bool TwoCallers = false;
  bool neighborProof() const {
    return TwoCallers || (LeftGlobal && RightGlobal);
  }
  bool entryEvidence() const {
    return MemberEnd || CallInputEnd || neighborProof();
  }
};

// No write to X0 and no intervening transfer. A BL must restore the
// caller's return address before a RET can return to that caller.
bool restoresAndReturns(const uint8_t *Code, size_t Bytes) {
  bool Link = false;
  for (size_t I = 0; I < Bytes; I += 4) {
    const uint32_t W = readLE<uint32_t>(Code + I);
    if (W == 0xd65f03c0 || W == 0xd65f0bff || W == 0xd65f0fff)
      return Link;                          // ret x30, retaa or retab
    if (W == 0xd50323bf || W == 0xd50323ff) // autiasp or autibsp
      continue;
    if (W == 0xf85f8e5e) { // ldr x30, [x18, #-8]!
      Link = true;
      continue;
    }
    if ((W & 0xffc003ff) == 0x910003ff && (W & 0x003fc000) &&
        !(W & 0x3c00)) // add sp, sp, #multiple-of-16
      continue;
    const auto Op = W & 0xffc003e0;
    const unsigned Rt = W & 31;
    if (Rt < 19 || Rt > 30)
      return false;
    Link |= Rt == 30;
    if (Op == 0xf94003e0) // ldr Xt, [sp, #imm]
      continue;
    const unsigned Rt2 = (W >> 10) & 31;
    if ((Op != 0xa94003e0 && Op != 0xa8c003e0) || // ldp, offset or post
        Rt == Rt2 || Rt2 < 19 || Rt2 > 30)
      return false;
    Link |= Rt2 == 30;
  }
  return false;
}

// Fixed-displacement integer access with a live base, a nonzero
// displacement and no writeback. A sign-extending load still reads the
// size in the encoding. For a pair we check both fields independently.
struct ArgumentAccess {
  unsigned Offset, Width;
  bool Pair;
};

std::optional<ArgumentAccess> argumentAccess(uint32_t W) {
  if ((W & 31) == 31 || ((W >> 5) & 31) > 28)
    return std::nullopt;
  if (aarch64::isUnsignedOffsetMemory(W)) {
    const auto Imm = (W >> 10) & 4095;
    const unsigned Size = W >> 30, Opc = (W >> 22) & 3;
    if (!Imm || (Opc >= 2 && Size + Opc > 4))
      return std::nullopt; // zero, PRFM or unallocated
    return ArgumentAccess{Imm << Size, 1u << Size, false};
  }
  // STP/LDP Wt,Wt2 or Xt,Xt2, signed offset addressing.
  if ((W & 0x7f800000u) != 0x29000000u)
    return std::nullopt;
  const unsigned Imm = (W >> 15) & 127, Second = (W >> 10) & 31;
  if (!Imm || Imm >= 64 || Second == 31 || Second == (W & 31))
    return std::nullopt;
  const unsigned Width = 4u << (W >> 31);
  return ArgumentAccess{Imm * Width, Width, true};
}

// Accept one branch to a return block in this same function. Bound
// the work even when many calls share an unusually long epilogue.
bool branchesToReturn(const Symbol &S, const uint8_t *Code, size_t Offset,
                      uint32_t Word) {
  const size_t Target = Offset + branch::a64BranchDisplacement(Word);
  constexpr size_t Budget = limits::loader::kKernelEntryArgumentInstructions *
                            branch::A64InstructionBytes;
  return Target < S.Size &&
         restoresAndReturns(Code + Target,
                            std::min<size_t>(Budget, S.Size - Target));
}

std::optional<size_t> forwardedResult(const DefinitionIndex &Definitions,
                                      const Symbol &S, const uint8_t *Code,
                                      llvm::ArrayRef<DirectSite> Calls,
                                      bool &CheckVoidExits) {
  std::optional<va_t> Dest;
  for (const auto &[Offset, Callee] : Calls) {
    if (Offset + 8 > S.Size)
      continue;
    const auto *After = Code + Offset + 4;
    const auto Next = readLE<uint32_t>(After);
    if (branch::A64Branch.matches(Next)) {
      if (!CheckVoidExits)
        CheckVoidExits = branchesToReturn(S, Code, Offset + 4, Next);
      continue;
    }
    if (!restoresAndReturns(After, S.Size - Offset - 4))
      continue;
    if (Callee == InvalidVA || (Dest && Callee != *Dest)) {
      CheckVoidExits = true;
      return std::nullopt;
    }
    Dest = Callee;
  }
  if (Dest)
    if (const auto I = Definitions.ByAddress.find(*Dest);
        I && Definitions.Entries[*I].Global)
      return I;
  return std::nullopt;
}

void collectLocalDefinition(
    const ExtentEvidence &E, const DefinitionIndex &Definitions,
    const Symbol &S, size_t Index, size_t SymbolIndex,
    const ExtentEvidence::Interval &Region,
    llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
    llvm::ArrayRef<DirectSite> Calls, bool Published,
    std::vector<LocalDefinition> &Locals,
    std::vector<std::pair<va_t, uint8_t>> &VoidCandidates) {
  const auto Binding = Definitions.Entries[Index];
  if (S.Size < 8 || Binding.Name.empty() || Binding.Global ||
      Binding.Name != S.Name ||
      Binding.Name.find_first_of(".$") != llvm::StringRef::npos ||
      (!Region.Storage.empty() &&
       Region.Storage.front().first < S.Addr + S.Size))
    return;
  const auto *Code = fileBytes(E.Image, S.Addr, S.Size, true);
  if (!Code)
    return;
  constexpr size_t Budget = limits::loader::kKernelEntryArgumentInstructions *
                            branch::A64InstructionBytes;
  size_t Prefix = 0, ThroughTransfer = 0;
  bool Access = false, ForwardJump = false, ThreadPointer = false;
  // Cheap upper bound. Only the decoded write masks below can establish
  // that a register still carries a specific entry argument.
  uint32_t Bases = 0xff;
  const auto PotentialMember = [&](uint32_t W) {
    if (pointerCopy(W) && (Bases & (1u << ((W >> 16) & 31))))
      Bases |= 1u << (W & 31);
    return argumentAccess(W) && (Bases & (1u << ((W >> 5) & 31)));
  };
  size_t Join = 0;
  std::optional<va_t> FirstCall;
  while (Prefix < S.Size) {
    const auto W = readLE<uint32_t>(Code + Prefix);
    // A prologue may fetch current or a per-CPU base into a temporary.
    // Keep the write in the register walk so that it also kills a
    // previous copy of an incoming pointer.
    const unsigned Rt = W & 31;
    const bool Temporary = Rt >= 8 && Rt <= 17;
    const bool ReadSP = Temporary && (W & 0xffffffe0u) == 0xd5384100u;
    const bool ReadTP =
        Temporary && !Access && (W & 0xffffffe0u) == 0xd538d080u;
    ThreadPointer |= ReadTP;
    if (aarch64::isBranchOrSystem(W) && !isFunctionEntryMarkerWordAArch64(W) &&
        W != aarch64::kBTI_JC && W != aarch64::kNop && !ReadSP && !ReadTP) {
      ThroughTransfer = Prefix + 4;
      if (const auto Delta = branch::a64ConditionalBranchDisplacement(W)) {
        if (*Delta > 4 && static_cast<uint64_t>(*Delta) < S.Size - Prefix)
          Join = Prefix + *Delta;
        Prefix += 4;
      } else if (branch::A64BranchLink.matches(W))
        FirstCall = branch::a64BranchTarget(W, S.Addr + Prefix);
      else if (branch::A64Branch.matches(W)) {
        const auto Skip = branch::a64BranchDisplacement(W);
        ForwardJump = Skip > 4 && uint64_t(Skip) < S.Size - Prefix;
        Access &= ForwardJump;
      } else if (W != 0xd65f03c0 && W != 0xd65f0bff && W != 0xd65f0fff)
        Access = false;
      break;
    }
    Access |= PotentialMember(W);
    Prefix += 4;
    if (Prefix >= Budget)
      return;
  }
  if (!Prefix || Prefix == S.Size)
    return;
  Access &= E.Kernel.LocalTextStarts[Index];
  // The entry block including its first transfer must be stable. A
  // forwarded result depends on a later epilogue, hence on the whole body.
  const auto Stable = [&](size_t Bytes) {
    const auto End = S.Addr + Bytes;
    return (Region.Patches.empty() || Region.Patches.front().Site >= End) &&
           !dataPatchIn(DataPatches, S.Addr, End);
  };
  if (isSyscallWrapper(S.Name) ||
      E.Image.hasUnappliedCodeRelocation(S.Addr, S.Size))
    return;
  const bool Fixed = Stable(S.Size);
  if (!Fixed && !Stable(ThroughTransfer)) {
    // The TPIDR_EL1 and TPIDR_EL2 alternatives overwrite the same
    // temporary. Only the original pointer and the displacement in a
    // later field access matter here. Never infer a value of TPIDR
    // or use this exception for a result, an exit or a caller proof.
    const auto End = S.Addr + ThroughTransfer;
    if (!ThreadPointer || !Access || E.Image.IsRelocatable ||
        !E.Image.BytePatchRanges.empty() ||
        (!Region.Patches.empty() && Region.Patches.front().Site < End) ||
        dataPatchIn(E.ArgumentData, S.Addr, End))
      return;
  }
  bool CheckVoidExits = false;
  const auto Callee =
      Fixed ? forwardedResult(Definitions, S, Code, Calls, CheckVoidExits)
            : std::nullopt;
  CheckVoidExits = (CheckVoidExits || Published) && !Callee &&
                   E.Kernel.LocalTextStarts[Index];
  // An entry may jump over the loop body to the first test. Only
  // fields already read on entry count. Check the entire target body
  // independently, including the instructions skipped on the first trip.
  if (Access && ForwardJump)
    Access = Fixed && !E.Image.IsRelocatable &&
             callPad(readLE<uint32_t>(Code)) &&
             stableCaller(E, S, DataPatches) && closedCaller(E, S);
  size_t MemberEnd = Access ? Prefix : 0;
  size_t CallInputEnd =
      Fixed && FirstCall && E.Kernel.LocalTextStarts[Index] ? Prefix : 0;
  // On a forward guard, only the first fallthrough path precedes the
  // join. It needs two distinct fields and a complete input mask.
  if (Join && E.Kernel.LocalTextStarts[Index]) {
    size_t End = Prefix;
    bool More = false;
    while (End < Join && End < Budget) {
      const auto W = readLE<uint32_t>(Code + End);
      if (aarch64::isBranchOrSystem(W) && W != aarch64::kNop) {
        if (branch::a64ConditionalBranchDisplacement(W))
          End += 4;
        break;
      }
      More |= PotentialMember(W);
      End += 4;
    }
    if (More && End < Budget && (Fixed || Stable(End)))
      MemberEnd = End;
    if (Fixed && End < Budget)
      CallInputEnd = End;
  }
  const bool Ordered = Fixed && E.Kernel.LocalTextStarts[Index];
  bool VoidNoArgs = false;
  std::optional<uint8_t> VoidInputs;
  if (Ordered) {
    const bool CheckResult = !Published && !E.Image.IsRelocatable &&
                             E.Image.BytePatchRanges.empty() &&
                             !Calls.empty() &&
                             callPad(readLE<uint32_t>(Code)) &&
                             !E.Kernel.RoutineABIs.contains(S.Addr);
    const auto D = types::btfScalarDefinitionByID(
        *Definitions.Types, Binding.ID, CheckResult ? 8 : 0,
        /*RequireStatic=*/true);
    if (D && !D->Result.Bytes) {
      VoidNoArgs = D->Parameters.empty();
      if (CheckResult)
        VoidInputs = static_cast<uint8_t>(D->Parameters.size());
    }
  }
  const bool Left =
      Ordered && Index && Definitions.Entries[Index - 1].Global &&
      types::btfAdjacentDefinitions(
          *Definitions.Types, Definitions.Entries[Index - 1].ID, Binding.ID);
  const bool Right =
      Ordered && Index + 1 < Definitions.Entries.size() &&
      Definitions.Entries[Index + 1].Global &&
      types::btfAdjacentDefinitions(*Definitions.Types, Binding.ID,
                                    Definitions.Entries[Index + 1].ID);
  const bool Bind = MemberEnd || Callee || CallInputEnd || VoidNoArgs || Left ||
                    Right || CheckVoidExits;
  if (!Bind && !VoidInputs)
    return;
  if (!E.IDs.empty() && S.Addr >= 4) {
    const auto *Before = fileBytes(E.Image, S.Addr - 4, 4, true);
    if (!Before || E.IDs.contains(readLE<uint32_t>(Before)))
      return;
  }
  // The static spelling cannot establish the call interface. A
  // separate whole-image pass can check a direct void exit against
  // all actual uses, including conditional and indirect returns.
  if (VoidInputs)
    VoidCandidates.emplace_back(S.Addr, *VoidInputs);
  if (!Bind)
    return;
  // An alternative owner already has a kallsyms length. Prove the
  // interval separately, with both arms of each interior NOP/B selector.
  // Only the immutable prefix can provide field evidence. The separate
  // void exit check closes the whole body itself before accepting it.
  if (Published && MemberEnd) {
    ExtentEvidence::Sites Sites;
    if (Fixed || E.Image.IsRelocatable || !E.Image.BytePatchRanges.empty() ||
        !callPad(readLE<uint32_t>(Code)) ||
        !stableCaller(E, S, DataPatches, &Sites) || Sites.empty() ||
        !interiorSelectors(E.Kernel, Sites, S.Addr) ||
        !closedCaller(E, S, Sites))
      return;
  }
  if (E.Kernel.LocalTextStarts[Index] ||
      E.Kernel.EmbeddedTextNames->localDefinition(Index, S.Name)) {
    const bool Direct = Callee && FirstCall &&
                        *FirstCall == E.Kernel.EmbeddedTextStarts[*Callee];
    Locals.push_back({Index, SymbolIndex, Callee, Prefix, MemberEnd,
                      CallInputEnd, Direct, FirstCall.has_value(), VoidNoArgs,
                      Left, Right, CheckVoidExits});
  }
}

struct CallerPair {
  const Symbol *Body, *Neighbor, *Other;
};

// With just one adjacent global, require a second independent caller.
// Check only original BLs in closed, directly declared globals, before
// assigning deferred sizes or binding any private prototype. Multiple
// calls from one body count once.
void checkLocalCallers(const ExtentEvidence &E, const DefinitionIndex &D,
                       llvm::MutableArrayRef<LocalDefinition> Locals,
                       llvm::ArrayRef<LocalCall> Calls,
                       llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                       llvm::SmallVectorImpl<CallerPair> &Pairs) {
  const auto &Image = E.Image;
  if (Calls.empty() || Image.IsRelocatable || !Image.BytePatchRanges.empty())
    return;
  struct Evidence {
    LocalDefinition *Local;
    va_t Neighbor;
    const Symbol *Near = nullptr, *Other = nullptr;
    size_t Calls = 0;
  };
  llvm::DenseMap<size_t, Evidence> Needed;
  const auto &Starts = E.Kernel.EmbeddedTextStarts;
  for (auto &L : Locals) {
    if (L.LeftGlobal == L.RightGlobal)
      continue;
    const auto I = L.LeftGlobal ? L.Index - 1 : L.Index + 1;
    const auto &S = Image.Symbols[L.SymbolIndex];
    if (!D.Entries[I].Direct || E.Kernel.RoutineABIs.contains(S.Addr) ||
        (!L.LeftGlobal && S.Addr + S.Size != Starts[I]) ||
        !callPad(readLE<uint32_t>(Image.readVA(S.Addr, 4))) ||
        !stableCaller(E, S, DataPatches))
      continue;
    Needed.try_emplace(L.Index, Evidence{&L, Starts[I]});
  }
  if (Needed.empty())
    return;
  const Symbol *Last = nullptr;
  bool Verified = false;
  for (const auto &[CallerSymbol, TargetIndex] : Calls) {
    auto It = Needed.find(TargetIndex);
    if (It == Needed.end())
      continue;
    const auto &Caller = Image.Symbols[CallerSymbol];
    auto &C = It->second;
    ++C.Calls;
    const bool Near = Caller.Addr == C.Neighbor;
    if ((Near ? C.Near : C.Other) ||
        (Near && C.Local->LeftGlobal &&
         Caller.Addr + Caller.Size != Starts[TargetIndex]))
      continue;
    if (Last != &Caller) {
      Last = &Caller;
      Verified = !E.Kernel.RoutineABIs.contains(Caller.Addr) &&
                 callPad(readLE<uint32_t>(Image.readVA(Caller.Addr, 4))) &&
                 stableCaller(E, Caller, DataPatches) &&
                 closedCaller(E, Caller);
    }
    if (!Verified)
      continue;
    (Near ? C.Near : C.Other) = &Caller;
    C.Local->TwoCallers = C.Near && C.Other;
  }
  for (const auto &Item : Needed) {
    const auto &C = Item.second;
    if (C.Calls == 2 && C.Local->TwoCallers)
      Pairs.push_back({&Image.Symbols[C.Local->SymbolIndex], C.Near, C.Other});
  }
}

// A register copy is optional evidence. Do not require a saved copy to
// access a whole field when the original input already does so. A saved
// copy can also address a subfield or its containing structure. When the
// proof needs copies, every access through a copy must match.
struct EntryMembers {
  uint32_t Live = 0xff;
  uint8_t Origin[29] = {0, 1, 2, 3, 4, 5, 6, 7};
  std::optional<std::pair<unsigned, unsigned>> First;
  bool Direct = false, Multiple = false, CopiesAgree = true;

  bool observe(const types::BTFIntegerCallIndex &Types, uint32_t ID,
               uint32_t Inputs, uint32_t W, uint32_t Reads, uint32_t Writes) {
    const auto Old = Live;
    Live &= ~Writes;
    if (pointerCopy(W)) {
      const unsigned To = W & 31, From = (W >> 16) & 31;
      if (To <= 28 && (Old & Reads & (1u << From)) && (Writes & (1u << To))) {
        Origin[To] = Origin[From];
        Live |= 1u << To;
      }
    }
    const auto Access = argumentAccess(W);
    if (!Access)
      return true;
    const auto Base = (W >> 5) & 31;
    const auto Bit = 1u << Base;
    if (!(Old & Reads & Bit))
      return true;
    const unsigned Arg = Origin[Base];
    const auto [Offset, Width, Pair] = *Access;
    if (!types::btfParameterMemberAt(Types, ID, Arg, Offset, Width) ||
        (Pair &&
         !types::btfParameterMemberAt(Types, ID, Arg, Offset + Width, Width))) {
      // A pair may copy an entire object or an array. Its lanes
      // need not be individual members. Use it as field evidence
      // only when both lanes match complete fields.
      if (Pair)
        return true;
      CopiesAgree = false;
      return !(Inputs & Bit);
    }
    Direct |= (Inputs & Bit) != 0;
    Multiple |= Pair;
    const auto Field = std::make_pair(Arg, Offset);
    if (!First)
      First = Field;
    else
      Multiple |= *First != Field;
    return true;
  }
};

// A local definition can pass a pointer to an independently declared
// public callee. Match the record and check the argument's value along
// every path to the call. Never use another inferred local as a witness.
template <typename Lookup>
bool passesPublicInput(RegisterMasks &Masks, const ExtentEvidence &E,
                       const DefinitionIndex &Definitions, const Symbol &S,
                       const uint8_t *Code, const LocalDefinition &L,
                       uint32_t Entry, uint32_t Missing, uint32_t Declared,
                       const Lookup &Find) {
  if (Missing && (!L.FirstCall || (Missing & ~Entry)))
    return false;
  llvm::SmallVector<ReceiverSite, 2> Calls;
  uint32_t Positions = 0;
  for (size_t Off = L.Prefix; Off < S.Size; Off += 4) {
    if (Missing && Off > L.Prefix)
      return false;
    const auto W = readLE<uint32_t>(Code + Off);
    if (!branch::A64BranchLink.matches(W))
      continue;
    const auto Dest = branch::a64BranchTarget(W, S.Addr + Off);
    if (!Dest)
      continue;
    const auto I = Definitions.ByAddress.find(*Dest);
    if (!I || !Definitions.Entries[*I].Global ||
        E.Kernel.RoutineABIs.contains(*Dest))
      continue;
    const auto *Known = Find(*Dest);
    if (!Known || Known->Parameters.size() > 8)
      continue;
    const auto Shared = types::btfSharedRecordArguments(
        *Definitions.Types, S.Name, Definitions.Entries[*I].Name);
    if (Off == L.Prefix && L.FirstCall) {
      // A first BL may receive an unchanged pointer without a separate
      // instruction read. No undeclared argument can be passed that way.
      const uint32_t Passed = (1u << Known->Parameters.size()) - 1;
      if ((Entry & Passed & ~Declared) || (Missing & ~Shared.Same))
        return false;
      Missing = 0;
    }
    if (Shared.Same || Shared.Moved) {
      Positions |= Shared.Same | Shared.Moved;
      Calls.push_back({Off, *I, Shared});
    }
  }
  std::vector<size_t> Targets;
  for (; Positions; Positions &= Positions - 1) {
    checkReceiverFlow(Masks, E, Code, Definitions, S, Calls,
                      std::countr_zero(Positions), Targets);
    if (!Targets.empty())
      return true;
  }
  return false;
}

// A local definition can lie between the same two independently
// declared globals in the text and type tables. Require a direct call
// from one of those bodies. Never infer a binding from order alone.
template <typename Lookup>
bool calledByNeighbor(const ExtentEvidence &E, const DefinitionIndex &D,
                      const Symbol &S, const LocalDefinition &L,
                      llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                      const Lookup &Find) {
  const auto &Symbols = E.Image.Symbols;
  if (E.Image.IsRelocatable || !L.SymbolIndex ||
      L.SymbolIndex + 1 >= Symbols.size())
    return false;
  const auto &Left = Symbols[L.SymbolIndex - 1];
  const auto &Right = Symbols[L.SymbolIndex + 1];
  const auto Anchor = [&](size_t I, const Symbol &Body) {
    return Body.IsFunc && Body.Size &&
           Body.Addr == E.Kernel.EmbeddedTextStarts[I] &&
           Body.Name == D.Entries[I].Name &&
           !E.Kernel.RoutineABIs.contains(Body.Addr) && Find(Body.Addr);
  };
  if (!Anchor(L.Index - 1, Left) || !Anchor(L.Index + 1, Right) ||
      Left.Size != S.Addr - Left.Addr || S.Size != Right.Addr - S.Addr ||
      markedDataIn(E.Image, S.Addr, Right.Addr))
    return false;
  const auto Calls = [&](const Symbol &Body) {
    if (!stableCaller(E, Body, DataPatches))
      return false;
    const auto *Code = fileBytes(E.Image, Body.Addr, Body.Size, true);
    if (!Code)
      return false;
    for (size_t Off = 0; Off < Body.Size; Off += 4) {
      const auto W = readLE<uint32_t>(Code + Off);
      if (!branch::A64BranchLink.matches(W) ||
          branch::a64BranchTarget(W, Body.Addr + Off) != S.Addr)
        continue;
      return closedCaller(E, Body);
    }
    return false;
  };
  return Calls(Left) || Calls(Right);
}

// A private void function can end in calls to different public void
// functions or branch to a shared epilogue. Require a direct declaration
// for every such call. The entry must account for all declared arguments
// without relying on the calls themselves to supply any missing reads.
template <typename Lookup>
bool forwardsVoid(const ExtentEvidence &E, const DefinitionIndex &D,
                  const Symbol &S, const uint8_t *Code,
                  const LocalDefinition &L, uint32_t Extra,
                  llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                  const Lookup &Find) {
  ExtentEvidence::Sites Sites;
  if (E.Image.IsRelocatable || !E.Image.BytePatchRanges.empty() ||
      !stableCaller(E, S, DataPatches, &Sites) ||
      (!Sites.empty() && (!callPad(readLE<uint32_t>(Code)) ||
                          !interiorSelectors(E.Kernel, Sites, S.Addr))))
    return false;
  // A selector immediately after a call can change the exit being
  // checked. A NOP in the original bytes could hide a branch.
  for (const auto &P : Sites)
    if (branch::A64BranchLink.matches(
            readLE<uint32_t>(Code + (P.Site - S.Addr) - 4)))
      return false;
  bool Found = false;
  for (size_t Offset = L.Prefix; Offset + 8 <= S.Size; Offset += 4) {
    const auto Word = readLE<uint32_t>(Code + Offset);
    if (!branch::A64BranchLink.matches(Word))
      continue;
    const size_t Exit = Offset + 4;
    const auto Next = readLE<uint32_t>(Code + Exit);
    if (!(branch::A64Branch.matches(Next)
              ? branchesToReturn(S, Code, Exit, Next)
              : restoresAndReturns(Code + Exit, S.Size - Exit)))
      continue;
    // Keep the call, any jump to the epilogue and the complete
    // restoration sequence after the last patch.
    if (!Sites.empty()) {
      const auto Last = Sites.back().Site - S.Addr;
      if (Offset <= Last ||
          (branch::A64Branch.matches(Next) &&
           Exit + branch::a64BranchDisplacement(Next) <= Last))
        return false;
    }
    const auto Dest = branch::a64BranchTarget(Word, S.Addr + Offset);
    if (!Dest || E.Kernel.RoutineABIs.contains(*Dest))
      return false;
    const auto I = D.ByAddress.find(*Dest);
    if (!I || !D.Entries[*I].Direct)
      return false;
    const auto *Known = Find(*Dest);
    if (!Known || Known->Result.Bytes || Known->Parameters.size() > 8 ||
        (Offset == L.Prefix &&
         (Extra & ((1u << Known->Parameters.size()) - 1))))
      return false;
    Found = true;
  }
  return Found && closedCaller(E, S, Sites);
}

// Check live-in argument registers in the entry block. In particular,
// a register first written after a call cannot corroborate an extra
// parameter in a same-named static definition from another object.
template <typename Lookup>
bool readsDeclaredInputs(RegisterMasks &Masks, const ExtentEvidence &Evidence,
                         const DefinitionIndex &Definitions, const Symbol &S,
                         const LocalDefinition &L,
                         const types::BTFScalarDefinition &Local,
                         const types::BTFScalarDefinition *Known,
                         llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                         const Lookup &Find) {
  const auto Count = Local.Parameters.size();
  const auto *Code = fileBytes(Evidence.Image, S.Addr, S.Size, true);
  if (!Code)
    return false;
  const uint32_t Declared = (1u << Count) - 1;
  uint32_t EntryValues = 0xff, Seen = 0;
  EntryMembers Members;
  const auto Visit = [&](uint32_t W, size_t, uint32_t Reads, uint32_t Writes) {
    const auto Inputs = EntryValues;
    Seen |= Inputs & Reads;
    EntryValues &= ~Writes;
    if (Seen & ~Declared)
      return false;
    return Known ||
           Members.observe(*Definitions.Types, Definitions.Entries[L.Index].ID,
                           Inputs, W, Reads, Writes);
  };
  if (!Masks.visit(Code, S.Addr, L.Prefix, Visit))
    return false;
  if (!Known) {
    // A single matching displacement may belong to an unrelated
    // same-named static definition. If that argument still reaches the
    // first BL unchanged, reject the match when the destination takes
    // a different named record at that position. An inferred callee
    // declaration can never establish the match.
    if (L.FirstCall && Members.First && !Members.Multiple &&
        (EntryValues & (1u << Members.First->first))) {
      const auto Target = branch::a64BranchTarget(
          readLE<uint32_t>(Code + L.Prefix), S.Addr + L.Prefix);
      if (const auto I =
              Target ? Definitions.ByAddress.find(*Target) : std::nullopt) {
        const auto Name = Definitions.Entries[*I].Name;
        if (!Name.empty() &&
            (types::btfSharedRecordArguments(*Definitions.Types, S.Name, Name)
                 .Different &
             (1u << Members.First->first)))
          return false;
      }
    }
    // A possible shared return cannot authorize a field access that
    // the entry scan rejected at its first transfer.
    if (L.entryEvidence() && Seen == Declared &&
        (Members.Direct || (Members.CopiesAgree && Members.First)))
      return true;
    if (L.CheckVoidExits && !Local.Result.Bytes && Count && Seen == Declared &&
        Members.CopiesAgree &&
        forwardsVoid(Evidence, Definitions, S, Code, L, EntryValues & ~Declared,
                     DataPatches, Find))
      return true;
    const uint32_t Missing = Declared & ~Seen;
    const uint32_t AtTransfer = EntryValues;
    // Check the available fallthrough for conflicting accesses or extra
    // inputs. Reads here cannot establish a parameter on the taken path.
    if (!Members.CopiesAgree)
      return false;
    const bool CheckNeighbor =
        Declared && Seen == Declared && L.neighborProof();
    const size_t End = std::max(L.MemberEnd, L.CallInputEnd);
    if (End > L.Prefix) {
      if (!Masks.visit(Code + L.Prefix, S.Addr + L.Prefix, End - L.Prefix,
                       Visit) ||
          !Members.CopiesAgree)
        return false;
      if (L.MemberEnd == End && Members.Multiple && Seen == Declared)
        return true;
    }
    if (CheckNeighbor &&
        (L.TwoCallers ||
         calledByNeighbor(Evidence, Definitions, S, L, DataPatches, Find)))
      return true;
    return L.CallInputEnd &&
           llvm::any_of(Local.Parameters,
                        [](const auto &P) { return P.Type.Pointer; }) &&
           passesPublicInput(Masks, Evidence, Definitions, S, Code, L,
                             AtTransfer, Missing, Declared, Find);
  }
  if (!L.Direct)
    return Count && Seen == Declared;
  // The BL itself can pass a still-live pointer without a copy.
  // Require the same complete BTF record in that position. An
  // unchanged argument beyond the proposed signature conflicts.
  if (EntryValues & ~Declared & ((1u << Known->Parameters.size()) - 1))
    return false;
  if (Seen != Declared) {
    const auto Shared = types::btfSharedRecordArguments(
        *Definitions.Types, S.Name, Definitions.Entries[*L.Callee].Name);
    Seen |= EntryValues & Shared.Same;
  }
  return Seen == Declared;
}

// An empty static prototype has no member access to corroborate it.
// Look for a return that still holds the incoming x0. Check all arms
// for incoming argument reads, stopping at a verified call or once no
// input remains. A backward edge would need another data-flow round.
template <typename Lookup>
bool returnsWithoutArguments(RegisterMasks &Masks, const BinaryImage &Image,
                             const Symbol &S, const Lookup &Find) {
  constexpr unsigned Limit = limits::loader::kKernelEntryArgumentInstructions;
  const auto *Code = fileBytes(Image, S.Addr, S.Size, true);
  if (!Code)
    return false;
  const size_t Count = S.Size / 4;
  // Charge only the instructions reached with live arguments. A
  // conditional branch can skip a long body to a shared epilogue.
  // Visit the lowest pending address first so every predecessor's
  // inputs are accounted for when checking an instruction.
  struct Path {
    size_t Index;
    uint16_t Inputs;
  };
  llvm::SmallVector<Path, 4> Pending;
  const auto Follow = [&](size_t Index, uint16_t Inputs) {
    auto It = llvm::lower_bound(
        Pending, Index, [](const Path &P, size_t I) { return P.Index > I; });
    if (It != Pending.end() && It->Index == Index)
      It->Inputs |= Inputs;
    else
      Pending.insert(It, Path{Index, Inputs});
  };
  // x0 through x7 can carry arguments and x8 an indirect result.
  Pending.push_back({0, 0x1ff});
  unsigned Visited = 0;
  bool Unchanged = false;
  while (!Pending.empty()) {
    auto [I, Inputs] = Pending.pop_back_val();
    if (I >= Count || ++Visited > Limit)
      return false;
    const auto *Next = Code + 4 * I;
    const auto PC = S.Addr + 4 * I;
    const uint32_t W = readLE<uint32_t>(Next);
    if (W == 0xd65f03c0 || W == 0xd65f0bff || W == 0xd65f0fff) {
      Unchanged |= Inputs & 1;
      continue;
    }
    if (branch::A64BranchLink.matches(W)) {
      const auto Target = branch::a64BranchTarget(W, PC);
      const auto *Dest = Target ? Find(*Target) : nullptr;
      if (!Dest || Dest->Parameters.size() > 8 ||
          (Inputs & ((1u << Dest->Parameters.size()) - 1)))
        return false;
      continue;
    }
    const bool Jump = branch::A64Branch.matches(W);
    auto Delta = branch::a64ConditionalBranchDisplacement(W);
    if (Jump)
      Delta = branch::a64BranchDisplacement(W);
    // Reject indirect transfers, traps and conditions without two arms.
    if (aarch64::isBranchOrSystem(W) &&
        ((!Delta && (W >> 24) != 0xd5) ||
         (branch::A64ConditionalBranch.matches(W) && (W & 31) >= 14)))
      return false;
    if (!Masks.visit(Next, PC, 4,
                     [&](uint32_t, size_t, uint32_t Reads, uint32_t Writes) {
                       if (Reads & Inputs)
                         return false;
                       Inputs &= ~Writes;
                       return true;
                     }))
      return false;
    if (!Inputs)
      continue;
    if (Delta) {
      if (*Delta <= 0 || size_t(*Delta / 4) >= Count - I)
        return false;
      Follow(I + *Delta / 4, Inputs);
    }
    if (!Jump)
      Follow(I + 1, Inputs);
  }
  return Unchanged;
}

// A callback can keep its formal context parameter even when compiled
// without a single use. Its name only selects what to check. Require
// a closed, unmodified body, no read of x0, and independent evidence
// at every call that it cannot pass the context on.
bool ignoresContext(RegisterMasks &Masks, const ExtentEvidence &E,
                    const Symbol &S) {
  if (!stableCaller(E, S, E.ArgumentData) || !closedCaller(E, S))
    return false;
  const auto *Code = fileBytes(E.Image, S.Addr, S.Size, true);
  if (!Code || !callPad(readLE<uint32_t>(Code)))
    return false;
  const auto First = readLE<uint32_t>(Code);
  const auto Check = [&](uint32_t W, size_t At, uint32_t Reads, uint32_t) {
    if (Reads & 1)
      return false;
    if (!aarch64::isBranchOrSystem(W) || W == First ||
        (AArch64SignLR.matches(First) && W == (First | 0x80u)) ||
        W == aarch64::kNop || W == 0xd65f03c0 ||
        (W & 0xffffffe0u) == 0xd538d080u || // TPIDR_EL1
        (W & 0xffffffe0u) == 0xd5384240u || // CurrentEL
        (W & 0xffffffe0u) == 0xd53800a0u)   // MPIDR_EL1
      return true;
    if (branch::A64BranchLink.matches(W)) {
      const auto Target = branch::a64BranchTarget(W, S.Addr + At);
      if (!Target || !E.Kernel.hasEmbeddedFunctionStart(*Target))
        return false;
      const auto &ABIs = E.Kernel.RoutineABIs;
      if (auto It = ABIs.find(*Target); It != ABIs.end())
        return It->second == AArch64LinuxRoutineABI::VoidFunction;
      // A fresh constant immediately after the landing pad kills x0
      // even for an assembly helper without a declaration.
      Symbol Entry;
      Entry.Addr = *Target;
      Entry.Size = 8;
      Entry.IsFunc = true;
      const auto *Head = fileBytes(E.Image, *Target, 8, true);
      if (!Head || !callPad(readLE<uint32_t>(Head)) ||
          !stableCaller(E, Entry, E.ArgumentData) ||
          E.Kernel.hasEmbeddedTextStart(*Target + 4))
        return false;
      const auto Move = readLE<uint32_t>(Head + 4);
      return (Move & 0xff80001fu) == 0xd2800000u ||
             (Move & 0xffc0001fu) == 0x52800000u;
    }
    auto Delta = branch::a64ConditionalBranchDisplacement(W);
    if (branch::A64Branch.matches(W))
      Delta = branch::a64BranchDisplacement(W);
    return Delta && At + *Delta < S.Size;
  };
  return Masks.visit(Code, S.Addr, S.Size, Check);
}

// No local proved in this pass can supply another local's result.
void bindLocalDefinitions(RegisterMasks &Masks, const ExtentEvidence &Evidence,
                          AArch64LinuxKernelMetadata &Kernel,
                          const DefinitionIndex &Definitions,
                          llvm::ArrayRef<LocalDefinition> Locals,
                          llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
  const auto &Image = Evidence.Image;
  auto &Defs = Kernel.ScalarDefinitions;
  const size_t Original = Defs.size();
  const auto Find = [&](va_t A) -> types::BTFScalarDefinition * {
    auto End = Defs.begin() + Original;
    auto It =
        std::lower_bound(Defs.begin(), End, A, [](const auto &D, va_t Address) {
          return D.first < Address;
        });
    return It != End && It->first == A ? &It->second : nullptr;
  };
  for (const auto &L : Locals) {
    const auto &S = Image.Symbols[L.SymbolIndex];
    // A checked CFI signature can fix the registers but lack all
    // parameter names. Preserve the local proof in that case only.
    auto *Existing = Find(S.Addr);
    if (Kernel.RoutineABIs.contains(S.Addr) ||
        (S.Addr >= 4 && Image.DataInCode.contains(S.Addr - 4)) ||
        (Existing && (Existing->Parameters.empty() ||
                      llvm::any_of(Existing->Parameters, [](const auto &P) {
                        return !P.Name.empty();
                      }))))
      continue;
    if (!Existing && L.VoidNoArgs &&
        returnsWithoutArguments(Masks, Image, S, Find)) {
      Defs.emplace_back(S.Addr, types::BTFScalarDefinition{});
      continue;
    }
    const types::BTFScalarDefinition *Known = nullptr;
    if (L.Callee) {
      const auto Callee = Kernel.EmbeddedTextStarts[*L.Callee];
      if (Kernel.RoutineABIs.contains(Callee))
        continue;
      Known = Find(Callee);
    }
    if (!Known && !L.entryEvidence() && !L.CheckVoidExits)
      continue;
    auto Local = types::btfScalarDefinitionByID(
        *Definitions.Types, Definitions.Entries[L.Index].ID, 8,
        /*RequireStatic=*/true);
    if (!Local || (Existing && !sameScalarSignature(*Local, *Existing)) ||
        (!Known && !L.entryEvidence() &&
         (Local->Result.Bytes || Local->Parameters.empty())))
      continue;
    if (Known) {
      const auto &R = Known->Result;
      if (Known->Parameters.size() > 8 || R.Bytes != Local->Result.Bytes ||
          R.Signed != Local->Result.Signed ||
          R.Pointer != Local->Result.Pointer)
        continue;
    }
    if (!readsDeclaredInputs(Masks, Evidence, Definitions, S, L, *Local, Known,
                             DataPatches, Find))
      continue;
    if (Existing)
      Existing->Parameters = std::move(Local->Parameters);
    else
      Defs.emplace_back(S.Addr, std::move(*Local));
  }
  mergeDefinitions(Defs, Original);
}

// Linux generates __initstub__<module>__<counter>_<line>_<fn><level>.
// Match the complete local identifier before reading the level. In
// particular, a digit at the end of a function name belongs to the name.
bool initcallName(llvm::StringRef Stub, llvm::StringRef Local) {
  if (!Stub.consume_front("__initstub__kmod_") || Local.empty())
    return false;
  const auto [Module, ID] = Stub.split("__");
  const auto Identifier = [](llvm::StringRef S) {
    return !S.empty() &&
           llvm::all_of(S, [](char C) { return llvm::isAlnum(C) || C == '_'; });
  };
  llvm::StringRef Rest = ID;
  unsigned Counter, Line;
  if (!Identifier(Module) || !Identifier(Local) ||
      Rest.consumeInteger(10, Counter) || !Rest.consume_front("_") ||
      Rest.consumeInteger(10, Line) || !Line || !Rest.consume_front("_") ||
      !Rest.consume_front(Local))
    return false;
  if (Rest == "early" || Rest == "rootfs" || Rest == "con")
    return true;
  const bool Sync = Rest.consume_back("s");
  return Rest.size() == 1 && Rest.front() >= (Sync ? '1' : '0') &&
         Rest.front() <= '7';
}

// The public slot already has a checked branch to its private .cfi
// implementation. Accept only a frame around a single BL to the next
// entry. Neither the incoming argument registers nor the result may be
// set up by the wrapper. A shadow call stack push must have its pop.
bool initcallFrame(const BinaryImage &Image, const Symbol &S, va_t Entry) {
  const bool Shadow = S.Size == 36;
  if (!Shadow && S.Size != 28)
    return false;
  const auto *Code = fileBytes(Image, S.Addr, S.Size, true);
  if (!Code)
    return false;
  const auto W = [&](unsigned I) { return readLE<uint32_t>(Code + 4 * I); };
  const auto First = W(0);
  const unsigned F = Shadow ? 2 : 1;
  const unsigned End = S.Size / 4;
  if (!AArch64SignLR.matches(First) ||
      (Shadow && (W(1) != 0xf800865e || W(6) != 0xf85f8e5e)) ||
      W(F) != 0xa9bf7bfd || W(F + 1) != 0x910003fd || W(F + 3) != 0xa8c17bfd ||
      W(End - 2) != (First | 0x80u) || W(End - 1) != 0xd65f03c0)
    return false;
  const auto Call = W(F + 2);
  return branch::A64BranchLink.matches(Call) &&
         branch::a64BranchTarget(Call, S.Addr + 4 * (F + 2)) == Entry;
}

// Check for incoming arguments through the first transfer. A BL can
// pass a register without reading it in the preceding instructions.
// A known callee that needs such an input contradicts int(void).
bool initcallEntry(RegisterMasks &Masks, const ExtentEvidence &E,
                   const Symbol &S, const TextLabels &Declared,
                   ExtentEvidence::Sites Sites) {
  const auto *Code = fileBytes(E.Image, S.Addr, S.Size, true);
  if (!Code || !callPad(readLE<uint32_t>(Code)))
    return false;
  constexpr size_t Budget = limits::loader::kKernelEntryArgumentInstructions *
                            branch::A64InstructionBytes;
  // x0..x7 can carry arguments and x8 an indirect result.
  uint32_t Inputs = 0x1ff;
  for (size_t Off = 0; Off < S.Size && Off < Budget; Off += 4) {
    const auto At = S.Addr + Off;
    if (!Sites.empty() && Sites.front().Site <= At)
      return false;
    if (!Masks.visit(Code + Off, At, 4,
                     [&](uint32_t, size_t, uint32_t Reads, uint32_t Writes) {
                       if (Inputs & Reads)
                         return false;
                       Inputs &= ~Writes;
                       return true;
                     }))
      return false;
    const auto W = readLE<uint32_t>(Code + Off);
    if (!aarch64::isBranchOrSystem(W) || (W >> 24) == 0xd5)
      continue;
    if (W == 0xd65f03c0 || W == 0xd65f0bff || W == 0xd65f0fff)
      return !(Inputs & 1);
    if (!branch::A64BranchLink.matches(W))
      return isAArch64CallWord(W) ||
             (branch::a64ConditionalBranchDisplacement(W) &&
              (!branch::A64ConditionalBranch.matches(W) || (W & 31) < 14));
    auto Target = branch::a64BranchTarget(W, At);
    if (!Target)
      return false;
    const auto &Links = E.Kernel.ScalarForwarders;
    const auto Link =
        llvm::lower_bound(Links, *Target, [](const auto &P, va_t Addr) {
          return P.first < Addr;
        });
    if (Link != Links.end() && Link->first == *Target)
      Target = Link->second;
    if (const auto I = Declared.find(*Target)) {
      const auto N = E.Kernel.ScalarDefinitions[*I].second.Parameters.size();
      return N <= 8 && !(Inputs & ((1u << N) - 1));
    }
    return true;
  }
  return false;
}

// The two supported links point in opposite directions. With BTF the
// canonical public slot declares its private .cfi implementation. On
// older links a checked CFI group supplies the signature of the body
// and the slot forwards to it. Only the latter link can stand without
// a separate, matching BTF definition for the local initializer.
void bindInitcalls(RegisterMasks &Masks, const ExtentEvidence &E,
                   AArch64LinuxKernelMetadata &Kernel,
                   const KernelSymbols &Symbols, const DefinitionIndex &D,
                   const TextLabels &Declared, llvm::ArrayRef<CFIGroup> Groups,
                   llvm::ArrayRef<Symbol> Bodies,
                   llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
  if (E.Image.IsRelocatable || !E.Image.BytePatchRanges.empty() ||
      (!D.Types && Symbols.HasBTFLabel))
    return;
  auto &Defs = Kernel.ScalarDefinitions;
  const auto Original = Defs.size();
  const auto IsInit = [](const types::BTFScalarDefinition &T) {
    return T.Parameters.empty() && T.Result.Bytes == 4 && T.Result.Signed &&
           !T.Result.Pointer;
  };
  llvm::SmallVector<va_t, 8> Targets;
  for (const auto &[From, To] : Kernel.ScalarForwarders) {
    const auto Public = Declared.find(To);
    if (!Public || !IsInit(Defs[*Public].second))
      continue;
    const auto Slot = D.Types ? To : From;
    const auto Body = D.Types ? From : To;
    if (Slot < Symbols.CFIJumpTable.first ||
        Slot >= Symbols.CFIJumpTable.second)
      continue;
    const auto I = D.ByAddress.find(Slot);
    if (!I)
      continue;
    if (D.Types) {
      if (!D.Entries[*I].Global ||
          !D.Entries[*I].Name.starts_with("__initstub__kmod_"))
        continue;
    } else {
      const auto *G = groupAt(Groups, Slot);
      if (!G || !G->Signature || !G->Constraints.empty() ||
          !IsInit(*G->Signature))
        continue;
    }
    const auto Stub = llvm::lower_bound(
        Bodies, Body, [](const Symbol &S, va_t Addr) { return S.Addr < Addr; });
    if (Stub == Bodies.end() || Stub->Addr != Body || Stub + 1 == Bodies.end())
      continue;
    llvm::StringRef Base = Stub->Name;
    const auto &S = Stub[1];
    ExtentEvidence::Sites Sites;
    if (!Base.consume_back(".cfi") || !initcallName(Base, S.Name) ||
        !Kernel.EmbeddedTextNames->anyName(
            *I,
            [&](llvm::StringRef Name, bool Global) {
              return Global && Name == Base;
            },
            /*RequireUniqueGlobal=*/true) ||
        Stub->Addr + Stub->Size != S.Addr || S.Size < 8 ||
        Declared.find(S.Addr) || Kernel.RoutineABIs.contains(S.Addr) ||
        !initcallFrame(E.Image, *Stub, S.Addr) ||
        !stableCaller(E, *Stub, DataPatches) ||
        !stableCaller(E, S, DataPatches, D.Types ? &Sites : nullptr))
      continue;
    const auto J = D.ByAddress.find(S.Addr);
    if (!J || !*J || !Kernel.LocalTextStarts[*J] ||
        Kernel.EmbeddedTextStarts[*J - 1] != Body)
      continue;
    // A later selector does not change an independently declared
    // initializer's entry block. Without BTF require a stable body.
    if (!initcallEntry(Masks, E, S, Declared, Sites))
      continue;
    if (D.Types) {
      const auto &Local = D.Entries[*J];
      if (Local.Global || Local.Name != S.Name)
        continue;
      auto T = types::btfScalarDefinitionByID(*D.Types, Local.ID, 0,
                                              /*RequireStatic=*/true);
      if (!T || !IsInit(*T))
        continue;
    }
    Targets.push_back(S.Addr);
  }
  // Slot order need not match text order. No new binding can support
  // another one in this pass.
  llvm::sort(Targets);
  for (va_t Entry : llvm::make_range(Targets.begin(), llvm::unique(Targets)))
    Defs.emplace_back(Entry, types::BTFScalarDefinition{{4, true, false}, {}});
  mergeDefinitions(Defs, Original);
}

// Only now have we seen and sized a possible forward destination. An
// existing declaration, a specialist ABI or a checked KCFI preamble has
// its own binding rules. Do not consume a local as another caller.
void bindReceiverCalls(const BinaryImage &Image,
                       AArch64LinuxKernelMetadata &Kernel,
                       const DefinitionIndex &Definitions, size_t First,
                       std::vector<size_t> &Targets) {
  if (Targets.empty())
    return;
  auto &Defs = Kernel.ScalarDefinitions;
  const auto Known = Defs.size();
  llvm::sort(Targets);
  const auto End = Image.Symbols.end();
  auto Body = Image.Symbols.begin() + First;
  for (size_t I : llvm::make_range(Targets.begin(), llvm::unique(Targets))) {
    const auto Entry = Kernel.EmbeddedTextStarts[I];
    Body = std::lower_bound(
        Body, End, Entry, [](const Symbol &S, va_t PC) { return S.Addr < PC; });
    if (Body == End || Body->Addr != Entry || !Body->Size ||
        Body->Name != Definitions.Entries[I].Name ||
        Kernel.RoutineABIs.contains(Entry) ||
        (Entry >= 4 && Image.DataInCode.contains(Entry - 4)))
      continue;
    auto D = types::btfScalarDefinitionByID(*Definitions.Types,
                                            Definitions.Entries[I].ID, 8,
                                            /*RequireStatic=*/true);
    if (D && !contradictsEntryTest(Image, Kernel, I,
                                   readLE<uint32_t>(Image.readVA(Entry, 4)),
                                   D->Parameters.size()))
      Defs.emplace_back(Entry, std::move(*D));
  }
  mergeDefinitions(Defs, Known);
}

// A public wrapper passes its full argument list unchanged, then one
// constant flag. Require the first transfer to be the call itself. In
// particular, a W write also replaces the corresponding incoming X.
std::optional<bool> receiverFlag(RegisterMasks &Masks, const BinaryImage &Image,
                                 const Symbol &Caller, va_t Target,
                                 unsigned Position) {
  const auto *Code = fileBytes(Image, Caller.Addr, Caller.Size, true);
  if (!Code)
    return std::nullopt;
  std::optional<bool> Flag;
  const uint32_t Undeclared = 0xffu & (~0u << Position);
  constexpr size_t Budget = limits::loader::kKernelEntryArgumentInstructions *
                            branch::A64InstructionBytes;
  for (size_t Off = 0; Off < std::min<uint64_t>(Budget, Caller.Size);
       Off += 4) {
    const auto W = readLE<uint32_t>(Code + Off);
    if (branch::A64BranchLink.matches(W) &&
        branch::a64BranchTarget(W, Caller.Addr + Off) == Target)
      return Flag;
    if (callPad(W) || W == aarch64::kNop)
      continue;
    if (aarch64::isBranchOrSystem(W))
      return std::nullopt;
    // MOV Wn, WZR or MOVZ Wn, #0/#1.
    if (W == (0x2a1f03e0u | Position) || W == (0x52800000u | Position) ||
        W == (0x52800020u | Position)) {
      if (Flag)
        return std::nullopt;
      Flag = W == (0x52800020u | Position);
      continue;
    }
    if (!Masks.visit(Code + Off, Caller.Addr + Off, 4,
                     [&](uint32_t, size_t, uint32_t Reads, uint32_t Writes) {
                       return !(Writes & 0xff) && !(Reads & Undeclared);
                     }))
      return std::nullopt;
  }
  return std::nullopt;
}

// Optimizing a private receiver can fold one of two trailing flags,
// leaving both source parameters in BTF.
// A missing read alone says nothing about the ABI. Require two separately
// declared wrappers to supply opposite constants in the same position.
void refineReceiverFlags(RegisterMasks &Masks, const ExtentEvidence &E,
                         AArch64LinuxKernelMetadata &Kernel,
                         const DefinitionIndex &D,
                         llvm::ArrayRef<CallerPair> Pairs) {
  auto &Defs = Kernel.ScalarDefinitions;
  const auto Find = [&](va_t Addr) -> types::BTFScalarDefinition * {
    const auto It = llvm::lower_bound(
        Defs, Addr, [](const auto &T, va_t A) { return T.first < A; });
    return It != Defs.end() && It->first == Addr ? &It->second : nullptr;
  };
  llvm::SmallVector<types::BTFScalarDefinition *> Changes;
  for (const auto &[Body, Near, Other] : Pairs) {
    auto *Local = Find(Body->Addr);
    if (!Local || Local->Parameters.size() < 3 ||
        Local->Parameters.size() > 8 ||
        (Body->Addr >= 4 && E.Image.DataInCode.contains(Body->Addr - 4)))
      continue;
    const auto &Params = Local->Parameters;
    const unsigned N = Params.size() - 2;
    if (!sameCarrier(Params[N].Type, {4, false, false}) ||
        !sameCarrier(Params[N].Type, Params[N + 1].Type))
      continue;
    const auto Check = [&](const Symbol &Caller) -> std::optional<bool> {
      const auto *Public = Find(Caller.Addr);
      if (!Public || Public->Parameters.size() != N ||
          !sameCarrier(Public->Result, Local->Result))
        return std::nullopt;
      for (unsigned I = 0; I < N; ++I) {
        const auto &P = Public->Parameters[I];
        if (!sameCarrier(P.Type, Params[I].Type) || P.Name.empty() ||
            P.Name != Params[I].Name)
          return std::nullopt;
      }
      const auto Shared =
          types::btfSharedRecordArguments(*D.Types, Caller.Name, Body->Name);
      if (!(Shared.Same & 1))
        return std::nullopt;
      return receiverFlag(Masks, E.Image, Caller, Body->Addr, N);
    };
    const auto A = Check(*Near);
    if (!A)
      continue;
    const auto B = Check(*Other);
    if (!B || *A == *B || !closedCaller(E, *Body))
      continue;
    const auto *Code = fileBytes(E.Image, Body->Addr, Body->Size, true);
    if (!Code)
      continue;
    // Prove all retained inputs on the entry path, including the flag
    // before any guard. Check the entire body for additional inputs.
    // Even an untouched register can be passed through an outgoing BL.
    const auto First = readLE<uint32_t>(Code);
    const uint32_t Inputs = (1u << (N + 1)) - 1;
    uint32_t Missing = Inputs;
    const auto Visit = [&](uint32_t W, const cs_insn *Insn, auto Uses,
                           auto Outputs) {
      // The normal argument masks deliberately merge W and X. A read of
      // the high half cannot substantiate a 32-bit flag.
      if (llvm::is_contained(Uses, AARCH64_REG_X0 + N))
        return false;
      const auto Reads = RegisterMasks::mask(Uses);
      const auto Writes = RegisterMasks::mask(Outputs);
      if ((Reads | Writes) & 0xff & ~Inputs)
        return false;
      Missing &= ~Reads;
      if (Missing & Writes)
        return false;
      if (!aarch64::isBranchOrSystem(W) || callPad(W) || W == aarch64::kNop ||
          (AArch64SignLR.matches(First) && W == (First | 0x80u)))
        return true;
      const auto At = Insn->address - Body->Addr;
      if (const auto Delta = branch::a64ConditionalBranchDisplacement(W))
        return At + *Delta < Body->Size &&
               (!Missing ||
                (*Delta > 0 && !(Missing & (1u << N)) &&
                 (!branch::A64ConditionalBranch.matches(W) || (W & 15) < 14)));
      if (Missing)
        return false;
      if (W == 0xd65f03c0)
        return true;
      if (branch::A64Branch.matches(W))
        return At + branch::a64BranchDisplacement(W) < Body->Size;
      if (!branch::A64BranchLink.matches(W))
        return false;
      const auto Target = branch::a64BranchTarget(W, Insn->address);
      if (!Target)
        return false;
      const auto &ABIs = Kernel.RoutineABIs;
      if (auto It = ABIs.find(*Target); It != ABIs.end())
        return It->second == AArch64LinuxRoutineABI::MemoryCopy && N + 1 >= 3;
      const auto *Callee = Find(*Target);
      return Callee && Callee->Parameters.size() <= N + 1;
    };
    if (visitRegisters(Code, Body->Addr, Body->Size, Visit) && !Missing)
      Changes.push_back(Local);
  }
  // No change can prove another. The carriers agree, but the surviving
  // source name is ambiguous after specialization.
  for (auto *Local : Changes) {
    Local->Parameters.pop_back();
    Local->Parameters.back().Name.clear();
  }
}

// Some builds outline the inline list helpers many times, keeping one
// static FUNC per spelling. Authenticate each copy independently. The
// ordinary path must update both links. All failure branches must reach
// the matching public checker with the original register arguments.
std::optional<types::BTFScalarDefinition>
listUpdate(const BinaryImage &Image, const AArch64LinuxKernelMetadata &Kernel,
           const DefinitionIndex &Definitions, llvm::StringRef Name, va_t Entry,
           uint64_t Size) {
  const unsigned Args = llvm::StringSwitch<unsigned>(Name)
                            .Case("__list_del_entry", 1)
                            .Cases({"list_add", "list_add_tail"}, 2)
                            .Case("__list_add", 3)
                            .Default(0);
  const bool Remove = Args == 1;
  // The successful arm ends in two or three stores and RET. The other
  // arm signs and saves LR, reports, restores LR and returns.
  const unsigned Writes = Remove ? 2 : 3;
  if (!Args || Size <= (8 + Writes) * 4 || Size % 4)
    return std::nullopt;
  const auto *Body = fileBytes(Image, Entry, Size, true);
  if (!Body)
    return std::nullopt;
  const auto Word = [&](uint64_t I) { return readLE<uint32_t>(Body + I * 4); };
  const auto Checks = Size / 4 - 8 - Writes;
  const bool ReportFirst = Word(Checks) == 0xd503233f;
  const auto Failure = ReportFirst ? Checks : Checks + Writes + 1;
  const auto Store = ReportFirst ? Checks + 7 : Checks;
  if (Word(Store + Writes) != 0xd65f03c0 || Word(Failure) != 0xd503233f ||
      Word(Failure + 1) != 0xa9bf7bfd || Word(Failure + 2) != 0x910003fd ||
      !branch::A64BranchLink.matches(Word(Failure + 3)) ||
      Word(Failure + 4) != 0xa8c17bfd || Word(Failure + 5) != 0xd50323bf ||
      Word(Failure + 6) != 0xd65f03c0)
    return std::nullopt;
  const auto Target =
      branch::a64BranchTarget(Word(Failure + 3), Entry + (Failure + 3) * 4);
  if (!Target)
    return std::nullopt;
  const auto It = Kernel.RoutineABIs.find(*Target);
  const auto Kind = Remove ? AArch64LinuxRoutineABI::ListDeleteCheck
                           : AArch64LinuxRoutineABI::ListAddCheck;
  if (It == Kernel.RoutineABIs.end() || It->second != Kind)
    return std::nullopt;
  const auto &Types = *Definitions.Types;
  auto D = types::btfScalarDefinition(Types, Name, 8, /*RequireStatic=*/true);
  if (!D || D->Result.Bytes || D->Parameters.size() != Args ||
      !types::btfSelfPointerPair(Types, "list_head", "next", "prev"))
    return std::nullopt;
  for (unsigned I = 0; I < Args; ++I)
    if (!types::btfPointsTo(Types, Name, I, types::BTFPointerTarget::Struct,
                            "list_head"))
      return std::nullopt;

  // list_add uses head->next. list_add_tail inserts before head.
  // Both require the original head in X1, even for a specialized copy.
  uint64_t I = 0;
  enum : unsigned { Forward = 1, Backward = 2, NotPrev = 4, NotNext = 8 };
  unsigned Seen = 0;
  if (Name == "list_add") {
    if (Word(I++) != 0xf9400022) // ldr x2, [x1]
      return std::nullopt;
    Seen |= Forward;
  } else if (Name == "list_add_tail") {
    // mov x2, x1 followed by ldr x1, [x1, #8]
    if (Word(I++) != 0xaa0103e2 || Word(I++) != 0xf9400421)
      return std::nullopt;
    Seen |= Backward;
  }
  enum Role : uint8_t { Unknown, Node, Prev, Next, PrevNext, NextPrev };
  Role R[32] = {Node};
  if (!Remove) {
    R[1] = Prev;
    R[2] = Next;
  }
  std::optional<bool> EqualOnSuccess;
  for (; I < Checks; ++I) {
    const auto W = Word(I);
    const auto A = R[(W >> 5) & 31];
    const auto B = R[(W >> 16) & 31];
    if ((W & 0xfffff800) == 0xf9400000) { // ldr xD, [xN, #0 or #8]
      const unsigned Dest = W & 31;
      if (Dest < (Remove ? 1u : 3u) || Dest >= 18)
        return std::nullopt;
      const bool Back = W & 0x400;
      if (Remove && A == Node)
        R[Dest] = Back ? Prev : Next;
      else if (A == (Back ? Next : Prev)) {
        R[Dest] = Back ? NextPrev : PrevNext;
      } else {
        return std::nullopt;
      }
    } else if ((W & 0xffe0fc1f) == 0xeb00001f || // cmp xN, xM
               (W & 0xffe0ec10) == 0xfa400000) { // ccmp xN, xM, #nzcv, eq/ne
      const auto pair = [&](Role L, Role Rhs) {
        return (A == L && B == Rhs) || (A == Rhs && B == L);
      };
      const bool Conditional = (W & 0xffe0ec10) == 0xfa400000;
      if (Conditional != EqualOnSuccess.has_value())
        return std::nullopt;
      bool Equal = true;
      if (pair(NextPrev, Remove ? Node : Prev))
        Seen |= Backward;
      else if (pair(PrevNext, Remove ? Node : Next))
        Seen |= Forward;
      else if (!Remove && (pair(Node, Prev) || pair(Node, Next))) {
        Seen |= pair(Node, Prev) ? NotPrev : NotNext;
        Equal = false;
      } else {
        return std::nullopt;
      }
      // CCMP must run after success and set Z for a failure otherwise.
      if (Conditional &&
          (bool(W & 0x1000) == *EqualOnSuccess || bool(W & 4) == Equal))
        return std::nullopt;
      EqualOnSuccess = Equal;
    } else if (EqualOnSuccess && (W & 0xff00001e) == 0x54000000) {
      const auto Delta = branch::a64ConditionalBranchDisplacement(W);
      // The last guard may branch to the stores and fall through to
      // the report. Other branches must select the report on failure.
      const bool ToStores = ReportFirst && I + 1 == Checks;
      const auto Destination = ToStores ? Store : Failure;
      const bool BranchOnEqual = !(W & 1);
      if (Delta != static_cast<int64_t>((Destination - I) * 4) ||
          (BranchOnEqual == *EqualOnSuccess) != ToStores)
        return std::nullopt;
      EqualOnSuccess.reset();
    } else {
      return std::nullopt;
    }
  }
  const unsigned Required =
      Forward | Backward | (Remove ? 0 : NotPrev | NotNext);
  if (I != Checks || EqualOnSuccess || Seen != Required ||
      (Word(Checks - 1) & 0xff00001e) != 0x54000000)
    return std::nullopt;
  if (Remove) {
    const auto Back = Word(Store), Front = Word(Store + 1);
    if ((Back & 0xfffffc00) != 0xf9000400 || R[Back & 31] != Prev ||
        R[(Back >> 5) & 31] != Next || (Front & 0xfffffc00) != 0xf9000000 ||
        R[Front & 31] != Next || R[(Front >> 5) & 31] != Prev)
      return std::nullopt;
  } else if (Word(Store) != 0xf9000440 || Word(Store + 1) != 0xa9000402 ||
             Word(Store + 2) != 0xf9000020) {
    // Link node between prev and next, updating both directions.
    return std::nullopt;
  }
  return D;
}

// Traced accessors from asm-generic/io.h can have one BTF declaration
// but many local copies. The tracing hooks take a widened value. Their
// argument width is not the type of the accessor's argument or result.
// Bind a copy only after proving its extent and finding the matching
// access, incoming address register and two width-specific log calls.
void bindLoggedAccess(const BinaryImage &Image,
                      AArch64LinuxKernelMetadata &Kernel,
                      const DefinitionIndex &Definitions, const Symbol &S,
                      const LocalCopies &Copies, ExtentEvidence::Sites Sites,
                      llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                      ScalarDefinitions &HookDefinitions) {
  llvm::StringRef Suffix = S.Name;
  const bool Read = Suffix.consume_front("read");
  if (!Read && !Suffix.consume_front("write"))
    return;
  Suffix.consume_back("_relaxed");
  const unsigned Bytes = llvm::StringSwitch<unsigned>(Suffix)
                             .Case("b", 1)
                             .Case("w", 2)
                             .Case("l", 4)
                             .Case("q", 8)
                             .Default(0);
  if (!Bytes || !S.Size || Copies.Names.lookup(S.Addr) != S.Name ||
      Kernel.RoutineABIs.contains(S.Addr))
    return;
  if (dataPatchIn(DataPatches, S.Addr, S.Addr + S.Size))
    return;
  auto D = types::btfScalarDefinition(*Definitions.Types, S.Name, 8);
  if (!D || D->Parameters.size() != (Read ? 1 : 2) ||
      !D->Parameters.back().Type.Pointer || (!Read && D->Result.Bytes))
    return;
  const auto Value = Read ? D->Result : D->Parameters.front().Type;
  if (Value.Pointer || Value.Signed || Value.Bytes != Bytes)
    return;
  const auto *Code = fileBytes(Image, S.Addr, S.Size, true);
  if (!Code)
    return;
  // A validated LDR/LDAR alternative preserves the value path. It is not
  // a control-flow patch, so only the static keys constrain the log calls.
  llvm::SmallVector<ExtentEvidence::Selector, 2> Controls;
  for (const auto &Site : Sites)
    if (!Kernel.LoadAlternatives.contains(Site.Site))
      Controls.push_back(Site);
  Sites = Controls;
  // The log calls can be out of line behind a pair of static keys.
  // Neither the access nor a call may itself be a replacement site.
  if (!Sites.empty() &&
      (Sites.size() != 2 || llvm::any_of(Sites, [&](const auto &Site) {
         const auto It = llvm::lower_bound(
             Kernel.JumpLabels, Site.Site,
             [](const auto &J, va_t PC) { return J.Site < PC; });
         return It == Kernel.JumpLabels.end() || It->Site != Site.Site ||
                It->Target != Site.Target || It->InitiallyTaken;
       })))
    return;
  const auto Logger = [&](va_t Target, llvm::StringRef Name) {
    const auto It = Definitions.ByAddress.find(Target);
    if (!It)
      return false;
    const auto Binding = Definitions.Entries[*It];
    if (!Binding.Global || Binding.Name != Name)
      return false;
    // log_read_mmio(width, addr, caller, ...) omits the leading
    // u64 value accepted by all the other hooks.
    auto Hook =
        types::btfScalarDefinitionByID(*Definitions.Types, Binding.ID, 8);
    const unsigned W = Name == "log_read_mmio" ? 0 : 1;
    if (!Hook || Hook->Result.Bytes || Hook->Parameters.size() < W + 3 ||
        Hook->Parameters.size() > W + 4 ||
        !Hook->Parameters[W + 1].Type.Pointer)
      return false;
    for (unsigned I = 0; I < Hook->Parameters.size(); ++I) {
      const auto T = Hook->Parameters[I].Type;
      if (I != W + 1 && (T.Pointer || T.Signed || T.Bytes != (I == W ? 1 : 8)))
        return false;
    }
    const auto Before = [](const auto &D, va_t At) { return D.first < At; };
    const auto Known =
        llvm::lower_bound(Kernel.ScalarDefinitions, Target, Before);
    if ((Known == Kernel.ScalarDefinitions.end() || Known->first != Target) &&
        llvm::none_of(HookDefinitions,
                      [&](const auto &D) { return D.first == Target; }))
      HookDefinitions.emplace_back(Target, *Hook);
    return true;
  };
  const llvm::StringRef Before = Read ? "log_read_mmio" : "log_write_mmio";
  const llvm::StringRef After =
      Read ? "log_post_read_mmio" : "log_post_write_mmio";
  // Track argument copies up to the memory operation. In particular, a
  // store of a constant can come from a specialized zero-value clone.
  enum Source { Other, Address, Input };
  Source Registers[32]{};
  Registers[0] = Read ? Address : Input;
  if (!Read)
    Registers[1] = Address;
  va_t Access = InvalidVA, Calls[2]{};
  unsigned Count = 0;
  bool Width = false, Caller = false;
  const bool Valid = visitRegisters(
      Code, S.Addr, S.Size,
      [&](uint32_t Word, const cs_insn *Insn, auto, auto Writes) {
        const va_t PC = Insn->address;
        const unsigned Arg = Read && !Count ? 0 : 1;
        if (branch::A64BranchLink.matches(Word)) {
          const auto Target = branch::a64BranchTarget(Word, PC);
          const bool ValidLogger =
              Target && Width && Logger(*Target, Count ? After : Before);
          if (Count == 2 || !ValidLogger || !Caller)
            return false;
          Calls[Count++] = PC;
          Width = Caller = false;
          std::fill_n(Registers, 19, Other);
          return true;
        }
        if (isAArch64CallWord(Word))
          return false;
        if (isAArch64BlockEndWord(Word) ||
            branch::a64ConditionalBranchDisplacement(Word)) {
          // The inline access must be reached in straight-line code. The
          // cold tracing blocks have their own width setup after the return.
          Width = false;
          return Access != InvalidVA;
        }
        const unsigned Rt = Word & 31, Rn = (Word >> 5) & 31;
        const unsigned CallerReg = Read && !Count ? 2 : 3;
        const bool CallerLoad = aarch64::isUnsignedOffsetMemory(Word) &&
                                Rn == 31 && Rt == CallerReg &&
                                (Word & 0xfffc00) == 0x400c00 &&
                                ((Word >> 10) & 0xfff) == 3;
        if (aarch64::isUnsignedOffsetMemory(Word) && Rn != 31) {
          if (Access != InvalidVA || Registers[Rn] != Address || Rt == 31 ||
              (!Read && Registers[Rt] != Input) ||
              (Word & 0xfffc00) != (Read ? 0x400000u : 0u) ||
              (1u << (Word >> 30)) != Bytes)
            return false;
          Access = PC;
        }
        const auto Copy = Registers[(Word >> 16) & 31];
        for (auto Reg : Writes) {
          const auto N = registerNumber(Reg);
          if (!N)
            continue;
          Registers[*N] = Other;
          if (*N == Arg)
            Width = Word == (0x52800000 | (Bytes * 8 << 5) | Arg);
          if (*N == CallerReg)
            Caller = CallerLoad;
        }
        if (Rt <= 28 && ((Word & 0xffe0ffe0) == 0xaa0003e0 ||
                         ((Word & 0xffe0ffe0) == 0x2a0003e0 && Bytes <= 4 &&
                          Copy == Input)))
          Registers[Rt] = Copy;
        return true;
      });
  if (!Valid || Count != 2 || Access == InvalidVA)
    return;
  if (Sites.empty()
          ? !(Calls[0] < Access && Access < Calls[1])
          : !(Sites[0].Site < Access && Access < Sites[1].Site &&
              Sites[1].Site < Sites[0].Target && Sites[0].Target <= Calls[0] &&
              Calls[0] < Sites[1].Target && Sites[1].Target <= Calls[1]))
    return;
  Kernel.ScalarDefinitions.emplace_back(S.Addr, std::move(*D));
}

// A leaf returning its original destination need never write x0. For the
// public interfaces in linux/string.h, corroborate the name with a closed
// body that uses the arguments and preserves x0 across every instruction.
// This is independent of the assembly memcpy/memset and MOPS contracts.
bool preservesDestination(const BinaryImage &Image, const Symbol &S,
                          AArch64LinuxRoutineABI ABI) {
  const auto *Bytes = fileBytes(Image, S.Addr, S.Size, true);
  if (!Bytes || readLE<uint32_t>(Bytes + S.Size - 4) != 0xd65f03c0)
    return false;
  using Kind = AArch64LinuxRoutineABI;
  const bool String =
      ABI == Kind::StringWrite || ABI == Kind::BoundedStringWrite;
  const auto SourceReg =
      String || ABI == Kind::MemorySet64 ? AARCH64_REG_X1 : AARCH64_REG_W1;
  bool Dest = false, Source = false, Count = ABI == Kind::StringWrite;
  bool Store = false;
  const bool Valid = visitRegisters(
      Bytes, S.Addr, S.Size,
      [&](uint32_t Word, const cs_insn *Insn, auto Reads, auto Writes) {
        if (isAArch64CallWord(Word))
          return false;
        for (const auto Reg : Reads) {
          Dest |= Reg == AARCH64_REG_X0;
          Source |= Reg == SourceReg;
          Count |= Reg == AARCH64_REG_X2;
        }
        for (const auto Reg : Writes) {
          if (Reg == AARCH64_REG_X0 || Reg == AARCH64_REG_W0 ||
              (!Source && (Reg == AARCH64_REG_X1 || Reg == AARCH64_REG_W1)) ||
              (!Count && (Reg == AARCH64_REG_X2 || Reg == AARCH64_REG_W2)))
            return false;
        }
        if (String) {
          Store |=
              Insn->id == AARCH64_INS_STRB || Insn->id == AARCH64_INS_STURB;
          return true;
        }
        const auto &Ops = Insn->detail->aarch64;
        if (!Ops.op_count || Ops.operands[0].type != AARCH64_OP_REG ||
            Ops.operands[0].reg != SourceReg)
          return true;
        if (ABI == Kind::MemorySet16)
          Store |=
              Insn->id == AARCH64_INS_STRH || Insn->id == AARCH64_INS_STURH;
        else
          Store |= Insn->id == AARCH64_INS_STR || Insn->id == AARCH64_INS_STP ||
                   Insn->id == AARCH64_INS_STUR;
        return true;
      });
  return Valid && Dest && Source && Count && Store;
}

// A local BTF name alone need not denote a callable AAPCS64 definition.
// Require the type word of a fully checked KCFI transfer and independent
// witnesses to the type. Prefer strong globals. A private group
// instead needs a closed body and a unique static declaration at every
// participating entry. Never borrow another function's parameter names.
struct KCFIDefinitions {
  struct Group {
    BTFWitnesses Globals, Private;
    size_t GlobalSymbol = SIZE_MAX;
    bool Complete = false;
  };
  struct Local {
    uint32_t ID;
    size_t Index, SymbolIndex;
  };
  llvm::DenseMap<uint64_t, Group> Groups;
  std::vector<Local> Locals;
  // These definitions must never count towards their own proof.
  std::vector<std::pair<uint32_t, size_t>> Consumers;

  // Two static spellings alone are insufficient. Look for each entry
  // in a table of linked callback addresses, next to a distinct function
  // with a verified type word. Do not infer a type from the neighbour.
  static void
  checkCallbackTables(const ExtentEvidence &E, va_t BTFStart,
                      llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                      llvm::DenseSet<va_t> &Missing) {
    const auto &Image = E.Image;
    const auto &Kernel = E.Kernel;
    const auto [Begin, End] = Kernel.ReadOnlyData;
    if (Missing.empty() || !Kernel.LinkedTextBase || Image.IsRelocatable ||
        !Image.BytePatchRanges.empty() || Begin <= Image.Base || Begin % 8 ||
        BTFStart > End || BTFStart <= Begin || BTFStart - Begin < 16)
      return;
    const auto *Data = fileBytes(Image, Begin, BTFStart - Begin);
    if (!Data)
      return;
    const auto Entry = [&](va_t Pos) {
      const auto Offset =
          readLE<uint64_t>(Data + (Pos - Begin)) - *Kernel.LinkedTextBase;
      return Offset >= Begin - Image.Base || Offset % 4 ? InvalidVA
                                                        : Image.Base + Offset;
    };
    const auto Neighbor = [&](va_t Pos, va_t Address, va_t Pair) {
      const auto Other = Entry(Pos);
      if (Other == InvalidVA || Other < 4 || Other == Address ||
          !Kernel.hasEmbeddedFunctionStart(Other) ||
          !Image.DataInCode.contains(Other - 4) ||
          dataPatchIn(DataPatches, Pair, Pair + 16) ||
          dataPatchIn(E.Unresolved, Pair, Pair + 16) ||
          dataPatchIn(Kernel.ReplacementRanges, Pair, Pair + 16) ||
          Image.hasUnappliedCodeRelocation(Pair, 16))
        return false;
      const auto *Word = fileBytes(Image, Other - 4, 4, true);
      return Word && E.IDs.contains(readLE<uint32_t>(Word));
    };
    for (va_t Pos = Begin; Pos <= BTFStart - 8; Pos += 8) {
      const auto Address = Entry(Pos);
      if (Address == InvalidVA || !Missing.contains(Address))
        continue;
      if ((Pos > Begin && Neighbor(Pos - 8, Address, Pos - 8)) ||
          (Pos <= BTFStart - 16 && Neighbor(Pos + 8, Address, Pos))) {
        Missing.erase(Address);
        if (Missing.empty())
          break;
      }
    }
  }

  // Count the word before every text label, including rejected bindings
  // and alternative owners. With two locals require the entire group
  // and either a strong global or independent callback references.
  void checkCompleteGroups(const ExtentEvidence &E, va_t BTFStart,
                           llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
    llvm::DenseMap<uint64_t, size_t> Candidates;
    for (const auto &[ID, G] : Groups)
      if (G.Globals.Count <= 1 && !G.Globals.Conflict && G.Private.Count == 2 &&
          !G.Private.Conflict)
        Candidates.try_emplace(ID, 0);
    if (Candidates.empty())
      return;
    const auto &Image = E.Image;
    for (va_t Entry : E.Kernel.EmbeddedTextStarts) {
      if (Entry < 4)
        continue;
      const auto *Bytes = fileBytes(Image, Entry - 4, 4, true);
      if (!Bytes)
        continue;
      auto It = Candidates.find(readLE<uint32_t>(Bytes));
      if (It != Candidates.end())
        ++It->second;
    }
    // Recheck the unpatched body of every member independently. A
    // pending size or a previously published symbol cannot help here.
    const auto Stable = [&](size_t Index) {
      const auto &S = Image.Symbols[Index];
      return S.Addr >= 4 &&
             callPad(readLE<uint32_t>(Image.readVA(S.Addr, 4))) &&
             !dataPatchIn(DataPatches, S.Addr - 4, S.Addr) &&
             !dataPatchIn(E.Unresolved, S.Addr - 4, S.Addr) &&
             !Image.hasUnappliedCodeRelocation(S.Addr - 4, 4) &&
             stableCaller(E, S, DataPatches) && closedCaller(E, S);
    };
    for (const auto &[ID, Count] : Candidates) {
      auto &G = Groups.find(ID)->second;
      G.Complete = Count == G.Globals.Count + G.Private.Count &&
                   (!G.Globals.Count || Stable(G.GlobalSymbol));
    }
    llvm::DenseSet<va_t> Missing;
    for (const auto &L : Locals) {
      auto &G = Groups.find(L.ID)->second;
      if (!G.Complete)
        continue;
      if (!Stable(L.SymbolIndex))
        G.Complete = false;
      else if (!G.Globals.Count)
        Missing.insert(Image.Symbols[L.SymbolIndex].Addr);
    }
    if (Missing.empty())
      return;
    checkCallbackTables(E, BTFStart, DataPatches, Missing);
    for (const auto &L : Locals)
      if (Missing.contains(Image.Symbols[L.SymbolIndex].Addr))
        Groups.find(L.ID)->second.Complete = false;
  }

  void bind(const ExtentEvidence &E, AArch64LinuxKernelMetadata &Kernel,
            const DefinitionIndex &Definitions, va_t BTFStart,
            llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
    const auto &Image = E.Image;
    auto &Defs = Kernel.ScalarDefinitions;
    const size_t Known = Defs.size();
    const auto Bind = [&](size_t I, bool RequireStatic) {
      const auto Entry = Kernel.EmbeddedTextStarts[I];
      auto D = types::btfScalarDefinitionByID(
          *Definitions.Types, Definitions.Entries[I].ID, 8, RequireStatic);
      if (!D || contradictsEntryTest(Image, Kernel, I,
                                     readLE<uint32_t>(Image.readVA(Entry, 4)),
                                     D->Parameters.size()))
        return false;
      Defs.emplace_back(Entry, std::move(*D));
      return true;
    };
    for (const auto &[ID, I, SymbolIndex] : Locals) {
      auto &G = Groups[ID];
      const bool Private = G.Globals.Count < 2;
      if (G.Globals.Conflict ||
          (Private && (!Image.Symbols[SymbolIndex].Size || G.Private.Conflict)))
        continue;
      const auto FunctionID = Definitions.Entries[I].ID;
      if (G.Globals.Count &&
          !types::btfSameScalarTypes(*Definitions.Types, FunctionID,
                                     G.Globals.First)) {
        G.Private.Conflict = true;
        continue;
      }
      if (!Bind(I, Private))
        continue;
      if (Private)
        G.Private.observe(*Definitions.Types, FunctionID);
    }
    if (Image.Format == BinaryFormat::Raw || Image.Format == BinaryFormat::COFF)
      checkCompleteGroups(E, BTFStart, DataPatches);
    // A later definition can contradict an earlier one. Outside a
    // complete group, require two other witnesses at distinct entries.
    Defs.erase(
        std::remove_if(Defs.begin() + Known, Defs.end(),
                       [&](const auto &D) {
                         const auto ID =
                             readLE<uint32_t>(Image.readVA(D.first - 4, 4));
                         const auto &G = Groups.find(ID)->second;
                         return G.Globals.Count < 2 && !G.Complete &&
                                (G.Private.Conflict || G.Private.Count < 3);
                       }),
        Defs.end());
    // Each pass visits entries in address order. Merge the first run
    // before appending an interleaved run of additional definitions.
    mergeDefinitions(Defs, Known);
    const size_t Accepted = Defs.size();
    // The groups are complete now. A prepublished symbol or a type
    // after replacement storage can use an already established group,
    // with the same static linkage, entry test and complete type.
    for (const auto &[ID, I] : Consumers) {
      auto It = Groups.find(ID);
      if (It == Groups.end())
        continue;
      const auto &G = It->second;
      const bool Private = G.Globals.Count < 2;
      if (G.Globals.Conflict ||
          (Private && (G.Private.Conflict || G.Private.Count < 3)))
        continue;
      const auto Witness = Private ? G.Private.First : G.Globals.First;
      if (types::btfSameScalarTypes(*Definitions.Types,
                                    Definitions.Entries[I].ID, Witness))
        Bind(I, /*RequireStatic=*/true);
    }
    mergeDefinitions(Defs, Accepted);
  }
};

struct DestinationReturn {
  va_t Entry = InvalidVA;
  AArch64LinuxRoutineABI ABI;
};

void collectDestinationReturn(const BinaryImage &Image,
                              const AArch64LinuxKernelMetadata &Kernel,
                              const Symbol &S, size_t Index,
                              llvm::StringMap<DestinationReturn> &Candidates) {
  using ABI = AArch64LinuxRoutineABI;
  const auto Kind = llvm::StringSwitch<std::optional<ABI>>(S.Name)
                        .Cases({"strcpy", "strcat"}, ABI::StringWrite)
                        .Cases({"strncpy", "strncat"}, ABI::BoundedStringWrite)
                        .Case("memset16", ABI::MemorySet16)
                        .Case("memset32", ABI::MemorySet32)
                        .Case("memset64", ABI::MemorySet64)
                        .Default(std::nullopt);
  if (!Kind)
    return;
  const auto [It, Unique] =
      Candidates.try_emplace(S.Name, DestinationReturn{InvalidVA, *Kind});
  It->second.Entry = InvalidVA;
  if (Unique && S.Size &&
      Kernel.EmbeddedTextNames->anyName(Index,
                                        [&](llvm::StringRef Name, bool Global) {
                                          return Global && Name == S.Name;
                                        }) &&
      preservesDestination(Image, S, *Kind))
    It->second.Entry = S.Addr;
}

std::optional<AArch64LinuxRoutineABI> sveContextABI(llvm::StringRef Name,
                                                    GuestSVE Guest) {
  using ABI = AArch64LinuxRoutineABI;
  if (Name == "sve_save_state" || Name == "sve_load_state" ||
      Name == "sve_load_from_fpsimd_state" || Name == "sve_flush_live")
    return ABI::SVEContext;
  if (Guest == GuestSVE::Unknown)
    return std::nullopt;
  Name.consume_front("__kvm_nvhe_");
  if (Name != "__sve_restore_state" &&
      (Guest == GuestSVE::RestoreOnly || Name != "__sve_save_state"))
    return std::nullopt;
  return Guest == GuestSVE::WithFFR ? ABI::SVEGuestWithFFR : ABI::SVEContext;
}

// A build without BTI can begin directly with the first two bank
// transfers, a guest flag setup or the branch over the upper clears.
// Keep this evidence local to the matching global context helper.
std::optional<std::pair<std::string, AArch64LinuxRoutineABI>>
bareSVEName(const BinaryImage &Image, const KernelTextNames &Names,
            size_t Index, va_t Entry, uint32_t First, GuestSVE Guest) {
  const bool Setup = First == 0xd2800022u; // mov x2, #1
  const bool Clear = First == 0xb4000421u; // cbz x1, .+132
  if (!Setup && !Clear && !isAArch64SveRegisterTransferWord(First))
    return std::nullopt;
  const size_t Bytes = Setup ? 12 : 8;
  const auto *Code = fileBytes(Image, Entry, Bytes, true);
  if (!Code || !Names.fits(Index, Entry, Bytes))
    return std::nullopt;
  const auto Second = readLE<uint32_t>(Code + Bytes - 4);
  llvm::StringRef Expected;
  if (Clear) {
    if (!isAArch64VectorSelfMoveWord(Second) || (Second & 31) != 0)
      return std::nullopt;
    Expected = "sve_flush_live";
  } else {
    const auto Transfer = readLE<uint32_t>(Code + Bytes - 8);
    const bool Load = aarch64SveTransferIsLoad(Transfer);
    const auto BankWord = [&](uint32_t Word, unsigned Reg) {
      return isAArch64SveRegisterTransferWord(Word) &&
             aarch64SveTransferIsVector(Word) &&
             aarch64SveTransferIsLoad(Word) == Load && (Word & 1023) == Reg &&
             aarch64SveTransferMultiple(Word) == static_cast<int>(Reg) - 34;
    };
    if (!BankWord(Transfer, 0) || !BankWord(Second, 1))
      return std::nullopt;
    if (Setup)
      Expected = Load ? "__sve_restore_state" : "__sve_save_state";
    else
      Expected = Load ? "sve_load_state" : "sve_save_state";
  }
  std::optional<std::pair<std::string, AArch64LinuxRoutineABI>> Result;
  Names.anyName(
      Index,
      [&](llvm::StringRef Name, bool Global) {
        auto Local = Name;
        if (Setup)
          Local.consume_front("__kvm_nvhe_");
        if (!Global || Local != Expected)
          return false;
        const auto ABI = sveContextABI(Name, Guest);
        if (!ABI)
          return false;
        Result.emplace(Name.str(), *ABI);
        return true;
      },
      /*RequireUniqueGlobal=*/true);
  return Result;
}

// Linux's text section bounds inherit the global text binding from
// the linker script. They can coincide with the first instruction of
// a function. A matching suffix alone says nothing about the label.
bool textSectionBoundary(llvm::StringRef Name) {
  if (!Name.consume_front("__") ||
      (!Name.consume_back("_start") && !Name.consume_back("_end")))
    return false;
  return Name == "sched_text" || Name == "lock_text" ||
         Name == "cpuidle_text" || Name == "noinstr_text" ||
         Name == "kprobes_text" || Name == "entry_text" ||
         Name == "irqentry_text" || Name == "softirqentry_text" ||
         Name == "cfi_jt";
}

// Resolve a conflict only for one strong definition with one weak
// alias. Inspect the complete group, including previously skipped
// text labels. Neither spelling gives the entry a type or a size.
std::string strongTextAlias(const KernelTextNames &Names, size_t Index) {
  std::string Strong;
  bool Weak = false;
  const bool Bad = Names.anyTextName(Index, [&](llvm::StringRef Label) {
    if (Label.consume_front("W"))
      return std::exchange(Weak, true);
    if (!Label.consume_front("T") || !Strong.empty())
      return true;
    Strong = Label.str();
    return false;
  });
  if (Bad || !Weak)
    return {};
  return Strong;
}

// Without a type, require an independent entry marker and a single
// plausible text spelling. Mapping symbols and cold splits are not entries.
// Mirror the entry scanner's bounded lookbehind. A PAC/BTI spelling can
// also appear on a shrink-wrapped continuation; without a replacement
// storage boundary, require evidence that the preceding stream is closed.
bool unterminatedEntryFiller(const BinaryImage &Image,
                             const AArch64LinuxKernelMetadata &Kernel,
                             va_t Entry) {
  if (Entry < 4 || Kernel.isReplacementStorage(Entry - 4))
    return false;
  const bool SegmentStart = llvm::any_of(Image.Segments, [&](const auto &Seg) {
    return Seg.isExecutable() && Seg.VA == Entry;
  });
  for (size_t Words = 0; Words < limits::ir::kAArch64EntryFillerWords;
       ++Words) {
    const va_t Offset = 4 * (Words + 1);
    if (Entry < Offset)
      return !SegmentStart;
    const auto *Bytes = fileBytes(Image, Entry - Offset, 4, true);
    if (!Bytes)
      return true;
    const uint32_t Word = readLE<uint32_t>(Bytes);
    // Zero padding is not a closing stream even though it decodes as UDF.
    if (Word && isAArch64BlockEndWord(Word))
      return false;
    if (isFunctionEntryMarkerWordAArch64(Word) || Word == aarch64::kBTI_JC)
      return true;
  }
  return true;
}

std::string markedEntryName(const KernelTextNames &Names, size_t Index) {
  std::string Found;
  const bool Conflict = Names.anyTextName(Index, [&](llvm::StringRef Label) {
    const auto Name = Label.drop_front();
    if (unhashedName(Name, '$').contains('$') || Name.starts_with('.') ||
        Name.ends_with(".cold") || Name.contains(".cold.") ||
        Name.ends_with(".cfi_jt") || Name.starts_with("__typeid__") ||
        isVectorTable(Name))
      return false;
    // A section boundary inherits the linker script's global binding.
    // A local or weak spelling is another text label at this address:
    // it cannot name the routine itself and contradicts a unique alias.
    if (isLinkerAddress(Name) || textSectionBoundary(Name))
      return Label.front() != 'T';
    if (!Found.empty() && Found != Name) {
      // Clang can publish the plain and dotted hash spellings together.
      // Keep the shorter one only when both occur at this address.
      if (unhashedName(Name, '.') == Found)
        return false;
      if (unhashedName(Found, '.') != Name)
        return true;
    }
    Found = Name.str();
    return false;
  });
  if (Conflict)
    return strongTextAlias(Names, Index);
  return Found;
}

// Even after an unterminated run of filler, a unique global PAC entry
// followed by an optional shadow stack push and a negative, aligned
// STP of a callee-saved register and LR on SP can carry its own name.
// Neither the size nor the ABI follows.
bool signedFrameName(const ExtentEvidence &E, size_t Index, uint32_t First,
                     llvm::StringRef Name,
                     llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
  const auto Entry = E.Kernel.EmbeddedTextStarts[Index];
  const auto &Labels = *E.Kernel.EmbeddedTextNames;
  if (!AArch64SignLR.matches(First) || !Labels.fits(Index, Entry, 8))
    return false;
  const auto *Code = fileBytes(E.Image, Entry, 8, true);
  if (!Code)
    return false;
  auto Save = readLE<uint32_t>(Code + 4);
  const bool Shadow = Save == 0xf800865e; // STR X30, [X18], #8
  if (Shadow) {
    if (!Labels.fits(Index, Entry, 12))
      return false;
    const auto *Pair = fileBytes(E.Image, Entry + 8, 4, true);
    if (!Pair)
      return false;
    Save = readLE<uint32_t>(Pair);
  }
  const unsigned Reg = Save & 31;
  return (Save & 0xffe0ffe0u) == 0xa9a07be0u && Reg >= 19 && Reg <= 29 &&
         stableInstructions(E, Entry, Shadow ? 12 : 8, DataPatches) &&
         Labels.anyName(
             Index,
             [&](llvm::StringRef N, bool Global) {
               return Global && N == Name;
             },
             /*RequireUniqueGlobal=*/true);
}

// A sole local label after a return can be a complete signed leaf,
// even if a conditional transfer in mixed text targets its first word.
// Do not use a label alone, an interior PAC or an unmatched AUT as proof.
bool signedLeafAfterReturn(const ExtentEvidence &E, va_t Entry,
                           llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches,
                           RegisterDecoder &Decoder) {
  const auto &Starts = E.Kernel.EmbeddedTextStarts;
  const size_t Index = llvm::lower_bound(Starts, Entry) - Starts.begin();
  const auto &Labels = *E.Kernel.EmbeddedTextNames;
  if (Entry < 4 || !Labels.fits(Index, Entry, 12) ||
      !Labels.soleLocal(Index, markedEntryName(Labels, Index)))
    return false;
  const va_t Begin = Entry - 4, Limit = Labels.limit(Index);
  const auto *Code = fileBytes(E.Image, Begin, Limit - Begin, true);
  if (!Code || readLE<uint32_t>(Code) != 0xd65f03c0)
    return false;
  const auto PreservesSignature = [](uint32_t, const cs_insn *, auto,
                                     auto Writes) {
    return llvm::none_of(Writes, [](unsigned R) {
      return R == AARCH64_REG_LR || R == AARCH64_REG_W30 ||
             R == AARCH64_REG_SP || R == AARCH64_REG_WSP;
    });
  };
  const auto Auth = readLE<uint32_t>(Code + 4) | 0x80u;
  for (va_t PC = Entry + 4; PC <= Limit - 8; PC += 4) {
    const auto *At = Code + (PC - Begin);
    const auto Word = readLE<uint32_t>(At);
    if (Word == Auth) {
      const va_t End = PC + 8;
      return readLE<uint32_t>(At + 4) == 0xd65f03c0 &&
             Labels.fits(Index, Entry, End - Entry) &&
             stableInstructions(E, Begin, End - Begin, DataPatches) &&
             Decoder.visit(Code + 8, Entry + 4, PC - (Entry + 4),
                           PreservesSignature);
    }
    if (hasControlTransfer(Word) || isAArch64UnallocatedWord(Word) ||
        isFunctionEntryMarkerWordAArch64(Word))
      return false;
  }
  return false;
}

// In a flat Image, read-only data and code share one executable mapping.
// Once linker data, replacement storage and authenticated type words are
// excluded, a remaining conditional edge to a PAC prologue is control flow
// inside mixed text. It contradicts independent entry evidence for that
// local label; an unconditional branch or direct call remains entry evidence.
void markConditionalPACContinuations(
    BinaryImage &Image, const ExtentEvidence &E,
    llvm::ArrayRef<std::pair<va_t, va_t>> DataPatches) {
  const auto &Kernel = E.Kernel;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  if (Starts.empty() || Starts.size() != Kernel.LocalTextStarts.size())
    return;
  BranchTargetFilter Targets;
  llvm::DenseSet<va_t> Candidates;
  for (size_t I = 0; I != Starts.size(); ++I) {
    if (!Kernel.LocalTextStarts[I])
      continue;
    const auto *Bytes = fileBytes(Image, Starts[I], 4, true);
    if (!Bytes || !AArch64SignLR.matches(readLE<uint32_t>(Bytes)))
      continue;
    Candidates.insert(Starts[I]);
    Targets.include(Starts[I]);
  }
  if (Candidates.empty())
    return;
  llvm::DenseSet<va_t> Conditional, Independent;
  for (const auto &Seg : Image.Segments) {
    if (!Seg.isExecutable() || Seg.VA % 4)
      continue;
    const auto Size = std::min<uint64_t>(Seg.FileSz, Seg.Data.size());
    Targets.visit(
        {Seg.Data.data(), size_t(Size)}, Seg.VA, [&](va_t Site, va_t Target) {
          if (!Candidates.contains(Target) || Kernel.embeddedDataAt(Site) ||
              Kernel.isReplacementStorage(Site) ||
              Image.DataInCode.contains(Site))
            return;
          // Edges inside the same embedded interval are ordinary control
          // flow, whether they jump forwards or backwards.
          if (llvm::upper_bound(Starts, Target) ==
              llvm::upper_bound(Starts, Site))
            return;
          const auto *Bytes = fileBytes(Image, Site, 4, true);
          if (!Bytes)
            return;
          const uint32_t Word = readLE<uint32_t>(Bytes);
          if (branch::A64BranchOrLink.matches(Word)) {
            Independent.insert(Target);
            return;
          }
          if (kernelConditionalDisplacement(Word))
            Conditional.insert(Target);
        });
  }
  RegisterDecoder Decoder;
  for (va_t Target : Conditional)
    if (!Independent.contains(Target) &&
        !signedLeafAfterReturn(E, Target, DataPatches, Decoder))
      Image.ContinuationCodeStarts.insert(Target);
}

} // namespace

void publishEmbeddedFunctions(BinaryImage &Image, const KernelSymbols &Symbols,
                              AArch64LinuxKernelMetadata &Kernel,
                              const AlternativeExclusions &Excluded,
                              GuestSVE GuestABI,
                              [[maybe_unused]] llvm::StringRef ReleaseName,
                              AlternativeSymbolRange AlternativeSymbols,
                              llvm::ArrayRef<std::pair<va_t, va_t>> Frames) {
  const auto &DataPatches = Excluded.Data;
  const auto &Starts = Kernel.EmbeddedTextStarts;
  // An EFI stub can send the same Linux Image through the PE loader.
  // Both paths verified the Image and its embedded kallsyms.
  const bool FlatImage =
      Image.Format == BinaryFormat::Raw || Image.Format == BinaryFormat::COFF;
  ExtentWalk Walk;
  auto &Copies = Walk.Copies;
  KCFIDefinitions KCFI;
  BoundaryGaps Gaps;
  TableExtent Table(DataPatches);
  SplitExtents Splits;
  llvm::SmallVector<std::pair<size_t, uint64_t>, 8> DeferredSizes;
  llvm::SmallVector<std::pair<size_t, uint64_t>, 8> TableSizes;
  llvm::SmallVector<AlternativeDispatch, 2> Dispatches;
  std::vector<LocalDefinition> Locals;
  RegisterMasks Masks;
  std::vector<size_t> Receivers;
  std::vector<LocalCall> LocalCalls;
  llvm::StringMap<DestinationReturn> Destinations;
  auto Definitions = embeddedDefinitions(Image, Symbols, Kernel, Copies);
  ScalarDefinitions AddressTypes;
  ScalarDefinitions LoggedHooks;
  const auto CFI = Symbols.CFIJumpTable;
  const auto CFIRun = readEmbeddedCFIRun(Image, Kernel, CFI);
  if (Definitions.Types || CFI.first != CFI.second)
    Definitions.ByAddress.build(Starts);
  auto Groups = checkedCFIGroups(Image, Symbols, Kernel, Excluded,
                                 bool(Definitions.Types));
  const auto Syscalls = syscallTargets(Image, Symbols, Kernel);
  std::vector<va_t> Implementations;
  std::vector<size_t> FrameCandidates;
  std::vector<std::pair<va_t, va_t>> Forwarders;
#if defined(NEVERD_ANDROID12_GKI_ABI) || defined(NEVERD_ANDROID12_GKI_BUILD)
  const bool UseGKI = Kernel.Android12 && !Symbols.HasBTFLabel && FlatImage;
  llvm::DenseMap<va_t, va_t> ModuleSlots;
#endif
  std::vector<std::pair<va_t, llvm::StringRef>> CFIBodies;
  ExtentEvidence Evidence(Image, Kernel, Excluded, Frames);
  if (FlatImage)
    markConditionalPACContinuations(Image, Evidence, DataPatches);
  if (CFI.first == CFI.second)
    Evidence.IDs = checkedTypeIDs(Image);
  if (Definitions.Types && !Evidence.IDs.empty())
    Splits.index(Symbols);
  const size_t OriginalCount = Image.Symbols.size();
  // At most one additional function can be published per text start.
  // Assign indices only after reserving space for the recovered symbols.
  Image.Symbols.reserve(OriginalCount + Starts.size());
  llvm::DenseMap<va_t, size_t> Published;
  Published.reserve(OriginalCount);
  llvm::SmallVector<std::pair<size_t, va_t>, 8> WithheldMarkers;
  for (size_t I = 0; I != OriginalCount; ++I) {
    const auto &Sym = Image.Symbols[I];
    if (!Sym.IsFunc || Sym.Addr % 4)
      continue;
    Published.try_emplace(Sym.Addr, I);
    if (Sym.Origin == NameOrigin::Stated &&
        (libc::isNoReturnWhereverDefined(Sym.Name) ||
         Kernel.isNoReturnTextLabel(Sym.Addr, Sym.Name)))
      Evidence.NoReturn.insert(Sym.Addr);
  }
  Evidence.indexCalls(Copies, Definitions);
  // A raw kallsyms span ending in a trap needs the guarded-entry proof
  // below. Preserve an already published extent corroborated exactly by
  // a non-overlapping FDE, including anonymous typed leaves.
  for (size_t I = 0; I != OriginalCount; ++I) {
    auto &S = Image.Symbols[I];
    if (!S.IsFunc || S.Size < 4 || S.Size % 4)
      continue;
    const auto *End = fileBytes(Image, S.Addr + S.Size - 4, 4, true);
    if (End && endsBeforeDefinition(readLE<uint32_t>(End)))
      Evidence.discardLabelSpan(S);
  }
  // The walk can only add type words *before* the current entry.
  // Only previously marked data can cover this or a later entry.
  const va_t LastData =
      Image.DataInCode.empty() ? 0 : *Image.DataInCode.rbegin();
  std::optional<size_t> Previous;
  ExtentEvidence::Interval Remaining{Evidence.Selectors,
                                     Kernel.ReplacementRanges};
  Kernel.EmbeddedFunctionStarts.reserve(Starts.size());
  for (size_t I = 0; I != Starts.size(); ++I) {
    const va_t Entry = Starts[I];
    const auto Region = Remaining.takeBefore(Entry);
    // The original pass checked alignment, executable file bytes and
    // replacement ownership before accepting this text start.
    const uint32_t First = readLE<uint32_t>(Image.readVA(Entry, 4));
    if ((First >> 16) == 0 || isAArch64UnallocatedWord(First) ||
        (Entry <= LastData && Image.DataInCode.contains(Entry)))
      continue;
    Symbol S;
    bool WithheldMarker = false;
    const bool HasPreamble = hasTypePreamble(Evidence, I, Region);
    std::optional<va_t> Implementation;
    if (Entry >= CFI.first && Entry < CFI.second) {
      auto Slot = embeddedCFISlot(Image, Kernel, Symbols, Definitions, I, CFI,
                                  CFIRun, First);
      if (!Slot)
        continue;
      S = std::move(Slot->Stub);
      Implementation = Slot->Implementation;
    } else {
      if (Definitions.Types)
        S.Name = Definitions.Entries[I].Name.str();
      if (S.Name.empty() && !Copies.Paired.empty())
        S.Name = Copies.Paired.lookup(I).str();
      bool MarkerOnly = false;
      if (S.Name.empty() &&
          (HasPreamble || isFunctionEntryMarkerWordAArch64(First) ||
           First == aarch64::kBTI_JC)) {
        S.Name = markedEntryName(*Kernel.EmbeddedTextNames, I);
        MarkerOnly = !HasPreamble;
      }
      const bool LandingPad =
          First == aarch64::kBTI_C || First == aarch64::kBTI_JC;
      if (MarkerOnly && !LandingPad && !CFIRun.Targets.contains(Entry) &&
          !Kernel.RoutineABIs.contains(Entry) && !S.Name.empty() &&
          unterminatedEntryFiller(Image, Kernel, Entry) &&
          !signedFrameName(Evidence, I, First, S.Name, DataPatches))
        WithheldMarker = true;
      S.Addr = Entry;
      S.IsFunc = true;
    }
    // Require a sole strong spelling. On a build without BTI the
    // labels can start directly at the register bank. Source recovery
    // must still verify every transfer before publishing a declaration.
    if ((!Definitions.Types || Definitions.Entries[I].Name.empty()) &&
        !Kernel.LocalTextStarts[I] && !Implementation) {
      if (S.Name.empty()) {
        if (auto Bank = bareSVEName(Image, *Kernel.EmbeddedTextNames, I, Entry,
                                    First, GuestABI)) {
          S.Name = std::move(Bank->first);
          // A validated bare bank is stronger evidence than the generic
          // vector-state registration for the same bytes.
          Kernel.RoutineABIs.insert_or_assign(Entry, Bank->second);
        }
      } else if (auto ABI = sveContextABI(S.Name, GuestABI)) {
        if (Kernel.EmbeddedTextNames->anyName(
                I,
                [&](llvm::StringRef N, bool Global) {
                  return Global && N == S.Name;
                },
                /*RequireUniqueGlobal=*/true)) {
          // A guest release can refine a generic macro signature. A BTI
          // landing pad also brings the fixed FPSIMD restore here; the
          // bank alone knows less than its verified public declaration.
          auto [It, Added] = Kernel.RoutineABIs.try_emplace(Entry, *ABI);
          if (!Added && It->second != AArch64LinuxRoutineABI::SVELoadFromFPSIMD)
            It->second = *ABI;
        }
      }
    }
    // Never cross a filtered text label, a data symbol or a CFI slot.
    const bool Adjacent = Previous && I &&
                          Image.Symbols[*Previous].Addr == Starts[I - 1] &&
                          Kernel.EmbeddedTextNames->limit(I - 1) == Entry &&
                          (Entry < CFI.first || Starts[I - 1] >= CFI.second);
    // Kallsyms bounds these names. Check all their bytes together so
    // common valid spellings do not need a branch at every character.
    bool ValidName = !S.Name.empty();
    for (char C : S.Name)
      ValidName &= llvm::isAlnum(C) || C == '_' || C == '.' || C == '$';
    if (!ValidName) {
      if (Adjacent && Definitions.Types && !HasPreamble) {
        const bool Known = *Previous < OriginalCount;
        const auto Size =
            checkCaller(Evidence, Region, Image.Symbols[*Previous], I - 1,
                        Entry, Known, Walk);
        if (Size && !Known)
          DeferredSizes.emplace_back(*Previous, Size);
      }
      continue;
    }
    Kernel.EmbeddedFunctionStarts.push_back(Entry);
    if (HasPreamble)
      Image.DataInCode.emplace_hint(Image.DataInCode.end(), Entry - 4);
    if (Syscalls.contains(Entry)) {
      llvm::StringRef Name = S.Name;
      if (Implementation)
        Name.consume_back(".cfi_jt");
      if (isSyscallWrapper(Name)) {
        Kernel.RoutineABIs.try_emplace(Entry,
                                       AArch64LinuxRoutineABI::SyscallWrapper);
        if (Implementation)
          Implementations.push_back(*Implementation);
      }
    }
    if (Adjacent) {
      auto &Prior = Image.Symbols[*Previous];
      Table.clear();
      const auto Boundary =
          HasPreamble
              ? ExtentEnd::Preamble
              : (Definitions.Types && !Definitions.Entries[I].Name.empty()
                     ? ExtentEnd::Definition
                     : ExtentEnd::Label);
      Walk.Direct.clear();
      Walk.Record = Definitions.Types && *Previous >= OriginalCount &&
                    !Definitions.Entries[I - 1].Name.empty();
      const bool AlternativeOwner =
          FlatImage && AlternativeSymbols.contains(*Previous);
      const bool PublishedExtent =
          *Previous < OriginalCount && (Prior.Size || !AlternativeOwner);
      refineExtent(Evidence, Region, Prior, Entry, Boundary, PublishedExtent,
                   Walk, &Table, nullptr, AlternativeOwner);
      Walk.Record = false;
      // Local BL-to-next instructions do not produce a call result.
      // Only the unique BTF definition establishes a void(void) ABI.
      if (FlatImage && Definitions.Types && Prior.Size &&
          Region.Storage.size() == 1 &&
          Region.Storage.front().first == Prior.Addr + Prior.Size &&
          Region.Storage.front().second == Entry &&
          Definitions.Entries[I - 1].Name == Prior.Name &&
          !Kernel.RoutineABIs.contains(Prior.Addr) &&
          Image.BytePatchRanges.empty() && !Image.IsRelocatable) {
        const auto *Body = fileBytes(Image, Prior.Addr, Prior.Size, true);
        if (Body && linux_arm64::signedLinkChain(Body, Prior.Size) &&
            Kernel.EmbeddedTextNames->localDefinition(I - 1, Prior.Name) &&
            types::btfVoidParameters(*Definitions.Types, Prior.Name, 0))
          Kernel.RoutineABIs.try_emplace(Prior.Addr,
                                         AArch64LinuxRoutineABI::VoidFunction);
      }
      if (Definitions.Types && *Previous < OriginalCount && !Table.Size &&
          !Copies.Names.empty())
        checkCaller(Evidence, Region, Prior, I - 1, Entry, true, Walk);
      if (FlatImage && !Prior.Size && !Table.Size &&
          Region.Storage.size() == 1 &&
          Region.Storage.front().second == Entry &&
          Region.Patches.size() == 1 &&
          Region.Patches.front().Site == Prior.Addr + 4 &&
          Region.Patches.front().Target != InvalidVA)
        Dispatches.push_back({*Previous, Region.Storage.front().first, Entry,
                              Region.Patches.front().Target});
      if (Table.Size) {
        TableSizes.emplace_back(*Previous, Table.Size);
        // A switch can shrink-wrap a prologue after a return or BR.
        // Only keep interior markers after closing the entire walk.
        for (const auto Offset : Table.Markers)
          Kernel.EmbeddedSwitchMarkers.push_back(Prior.Addr + Offset);
      }
      const bool NextPatched =
          !Remaining.Patches.empty() && Remaining.Patches.front().Site == Entry;
      if (!Prior.Size && !Table.Size && Boundary == ExtentEnd::Label &&
          !NextPatched)
        if (auto Size =
                guardedTrapSize(Evidence, Region, DataPatches, I, First))
          DeferredSizes.emplace_back(*Previous, Size);
      if (!Table.Size && !Splits.empty() &&
          (!Prior.Size || Prior.Size == Entry - Prior.Addr))
        Splits.consider(Evidence, Region, DataPatches, Definitions, I,
                        *Previous, Boundary);
      if (Definitions.Types && !HasPreamble)
        Gaps.consider(Evidence, Region, DataPatches, Definitions, I, *Previous,
                      NextPatched);
      const bool PublishedOwner = *Previous < OriginalCount;
      if (Definitions.Types &&
          (!PublishedOwner ||
           (FlatImage && AlternativeSymbols.contains(*Previous) &&
            Kernel.LocalTextStarts[I - 1] && !Region.Patches.empty() &&
            Region.Storage.empty() && !Table.Size &&
            Prior.Size == Entry - Prior.Addr - (HasPreamble ? 4 : 0) &&
            Region.Patches.back().Site < Prior.Addr + Prior.Size)))
        collectLocalDefinition(Evidence, Definitions, Prior, I - 1, *Previous,
                               Region, DataPatches, Walk.Direct, PublishedOwner,
                               Locals, Kernel.LocalVoidCandidates);
      if (Definitions.Types) {
        if (!PublishedOwner)
          collectPublicCalls(Masks, Evidence, Definitions, Prior, I - 1,
                             Region.Patches, DataPatches, *Previous,
                             Walk.Direct, LocalCalls, Receivers);
        bindLoggedAccess(Image, Kernel, Definitions, Prior, Copies,
                         Region.Patches, DataPatches, LoggedHooks);
      }
      if (!Symbols.BTF.first && !Symbols.BTF.second &&
          *Previous >= OriginalCount && Region.Patches.empty() &&
          Region.Storage.empty())
        collectDestinationReturn(Image, Kernel, Prior, I - 1, Destinations);
    }

    const auto Existing = Published.find(Entry);
    // A local foo.cfi_jt may reach a foo with a declaration published
    // later in this walk. Check it once all ABIs are known.
    if (Implementation && Existing == Published.end()) {
      // A checked typeid label sharing the first slot is metadata.
      // It never supplies an extra definition or an extra branch.
      const auto LocalSlot = [&] {
        if (Kernel.LocalTextStarts[I])
          return true;
        const auto *G = groupAt(Groups, Entry);
        return Definitions.Types && G && G->Start == Entry && G->Signature &&
               Kernel.EmbeddedTextNames->labelledSlot(I, S.Name);
      };
      if (S.Name.ends_with(".cfi_jt") && LocalSlot() &&
          (Definitions.Types ? Definitions.Entries[I].Name.empty()
                             : groupAt(Groups, Entry) != nullptr))
        Forwarders.emplace_back(Entry, *Implementation);
#if defined(NEVERD_ANDROID12_GKI_ABI) || defined(NEVERD_ANDROID12_GKI_BUILD)
      else if (UseGKI && !Definitions.Types && !Image.IsRelocatable &&
               Image.BytePatchRanges.empty() && S.Name.ends_with(".cfi_jt") &&
               Kernel.EmbeddedTextNames->soleLocal(I, S.Name)) {
        // embeddedCFISlot checked the complete direct branch. Without a
        // group, require one strong implementation at that exact target
        // and stable instructions throughout the slot as well.
        const auto Body = Definitions.ByAddress.find(*Implementation);
        const auto Name = llvm::StringRef(S.Name).drop_back(7);
        if (Body &&
            Kernel.EmbeddedTextNames->anyName(
                *Body, [&](llvm::StringRef Label,
                           bool Global) { return Global && Label == Name; }) &&
            stableInstructions(Evidence, Entry, S.Size, DataPatches)) {
          auto [It, Added] = ModuleSlots.try_emplace(*Implementation, Entry);
          if (!Added)
            It->second = InvalidVA;
        }
      }
#endif
      else if (!Definitions.Types && !S.Name.ends_with(".cfi_jt") &&
               groupAt(Groups, Entry) &&
               Kernel.EmbeddedTextNames->anyName(
                   I,
                   [&](llvm::StringRef Name, bool Global) {
                     return Global && Name == S.Name;
                   },
                   /*RequireUniqueGlobal=*/true)) {
        // A public slot can be the only declaration for its private
        // foo.cfi implementation. The checked type applies to the body
        // reached by its exact branch, just as for foo.cfi_jt above.
        const auto Body = Definitions.ByAddress.find(*Implementation);
        if (Body && Kernel.LocalTextStarts[*Body])
          Forwarders.emplace_back(Entry, *Implementation);
      }
    }
    if (Definitions.Types && !Kernel.RoutineABIs.contains(Entry) &&
        (Existing == Published.end() ||
         Image.Symbols[Existing->second].Name == S.Name)) {
      const auto Binding = Definitions.Entries[I];
      // A local spelling needs the separate KCFI proof. At the end of
      // the walk the next label has also delimited each candidate body.
      if ((HasPreamble || (Adjacent && !Region.Storage.empty())) &&
          Kernel.LocalTextStarts[I] && Binding.Name == S.Name &&
          !isSyscallWrapper(S.Name) &&
          S.Name.find_first_of(".$") == std::string::npos) {
        if (HasPreamble && Existing == Published.end()) {
          const auto ID = readLE<uint32_t>(Image.readVA(Entry - 4, 4));
          KCFI.Locals.push_back({ID, I, Image.Symbols.size()});
        } else if (FlatImage &&
                   (Existing == Published.end() ||
                    AlternativeSymbols.contains(Existing->second)) &&
                   (Remaining.Patches.empty() ||
                    Remaining.Patches.front().Site != Entry) &&
                   !dataPatchIn(DataPatches, Entry - 4, Entry + 4) &&
                   !dataPatchIn(Evidence.Unresolved, Entry - 4, Entry + 4) &&
                   (HasPreamble ||
                    typeAfterStorage(Evidence, Region, Starts[I - 1], Entry,
                                     First))) {
          const auto ID = readLE<uint32_t>(Image.readVA(Entry - 4, 4));
          KCFI.Consumers.emplace_back(ID, I);
        }
      }
      if (Binding.NVHEPair && Binding.Name == S.Name && FlatImage &&
          !Implementation && !Image.IsRelocatable &&
          Image.BytePatchRanges.empty() &&
          S.Name.find_first_of(".$") == std::string::npos &&
          !isSyscallWrapper(S.Name)) {
        auto D = types::btfScalarDefinitionByID(*Definitions.Types, Binding.ID,
                                                /*RegisterCount=*/8);
        if (D && !contradictsEntryTest(Image, Kernel, I, First,
                                       D->Parameters.size()))
          AddressTypes.emplace_back(Entry, std::move(*D));
      }
      if (Binding.Global && Binding.Name == S.Name &&
          isSyscallWrapper(S.Name)) {
        if (!Implementation && FlatImage && Symbols.LinkText &&
            Image.BytePatchRanges.empty() && !Image.IsRelocatable)
          FrameCandidates.push_back(I);
      } else if (Binding.Global && Binding.Name == S.Name &&
                 S.Name.find_first_of(".$") == std::string::npos) {
        auto D = types::btfScalarDefinitionByID(*Definitions.Types, Binding.ID,
                                                /*RegisterCount=*/8);
        // AAPCS64 returns a single full unsigned word in x0 even
        // when it is the only member of a struct. Keep this projection
        // local to the address. It is not a scalar type witness.
        if (!D && !Implementation && FlatImage && Symbols.LinkText &&
            !Image.IsRelocatable && Image.BytePatchRanges.empty()) {
          auto WordResult = types::btfUnsignedWordResultByID(
              *Definitions.Types, Binding.ID, /*RegisterCount=*/8);
          if (WordResult &&
              !contradictsEntryTest(Image, Kernel, I, First,
                                    WordResult->Parameters.size()))
            AddressTypes.emplace_back(Entry, std::move(*WordResult));
        }
        size_t Body = I;
        uint32_t Word = First;
        if (D && Implementation) {
          // A public foo can itself be the slot. The branch and the
          // exact foo.cfi spelling were checked by embeddedCFISlot.
          Body = Definitions.ByAddress.find(*Implementation)
                     .value_or(Starts.size());
          Word = readLE<uint32_t>(Image.readVA(*Implementation, 4));
          if (Body == Starts.size() || !Kernel.LocalTextStarts[Body] ||
              !Definitions.Entries[Body].Name.empty() ||
              Published.contains(*Implementation) ||
              Kernel.RoutineABIs.contains(*Implementation) ||
              (Word >> 16) == 0 || isAArch64UnallocatedWord(Word) ||
              Image.DataInCode.contains(*Implementation))
            D.reset();
        }
        if (D && !contradictsEntryTest(Image, Kernel, Body, Word,
                                       D->Parameters.size())) {
          if (!Implementation && FlatImage)
            if (auto Mask = inactiveLockdepArguments(*Definitions.Types,
                                                     Binding.Name, *D))
              Kernel.UnusedArgumentRegisters.try_emplace(Entry, Mask);
          if (!Implementation && FlatImage && Symbols.LinkText &&
              Image.BytePatchRanges.empty() && !Image.IsRelocatable) {
            auto Name = Binding.Name;
            if (Name.consume_front("__traceiter_"))
              if (auto Site = traceCallback(
                      Evidence, Symbols, I, Name, *D,
                      Excluded.TraceData ? *Excluded.TraceData : DataPatches))
                recordTraceWidths(Kernel, *Site, *D);
          }
          Kernel.ScalarDefinitions.emplace_back(Entry, std::move(*D));
          Definitions.Entries[I].Direct = !Implementation;
          if (HasPreamble && Existing == Published.end()) {
            auto &G = KCFI.Groups[readLE<uint32_t>(Image.readVA(Entry - 4, 4))];
            G.Globals.observe(*Definitions.Types, Binding.ID);
            G.GlobalSymbol = Image.Symbols.size();
          }
          if (Implementation) {
            Forwarders.emplace_back(*Implementation, Entry);
            CFIBodies.emplace_back(*Implementation, Binding.Name);
          }
        }
      }
    }
    if (Existing == Published.end()) {
      Previous = Image.Symbols.size();
      if (WithheldMarker) {
        // Keep the bytes in the extent walk, but do not turn an arbitrary
        // kallsyms spelling after unclosed filler into a stated name.
        S.Name = (kAutoFuncPrefix + llvm::utohexstr(Entry)).str();
        S.Origin = NameOrigin::Synthesized;
        S.IsBoundaryGuess = true;
        WithheldMarkers.emplace_back(*Previous, Entry);
      }
      Image.Symbols.push_back(std::move(S));
    } else {
      // Keep the spelling and ABI established by the specialized passes.
      Previous = Existing->second;
    }
  }
  llvm::SmallVector<CallerPair> Pairs;
  checkLocalCallers(Evidence, Definitions, Locals, LocalCalls, DataPatches,
                    Pairs);
  KCFI.bind(Evidence, Kernel, Definitions, Symbols.BTF.first, DataPatches);
  bindReceiverCalls(Image, Kernel, Definitions, OriginalCount, Receivers);
  if (FlatImage && !Pairs.empty())
    refineReceiverFlags(Masks, Evidence, Kernel, Definitions, Pairs);
  Gaps.apply(Image, Evidence, Definitions, OriginalCount, Published,
             AlternativeSymbols, DataPatches);
  // Argument proofs above require direct edges only. Keep a newly sized
  // switch out of those proofs, even if it precedes the local it calls.
  for (const auto &[Index, Size] : TableSizes)
    Image.Symbols[Index].Size = Size;
  // The symbols added during the walk are in address order. Keep
  // subsequent additions out of proofs that rely on this ordering.
  const size_t RecoveredCount = Image.Symbols.size() - OriginalCount;
  // A forward fallback must have its own extent before proving a
  // dispatcher. Defer all new sizes so they cannot prove one another.
  for (const auto &D : Dispatches) {
    const auto &Owner = Image.Symbols[D.Index];
    if (Owner.Size || !Kernel.hasEmbeddedTextStart(D.Target))
      continue;
    const Symbol *Fallback;
    if (auto It = Published.find(D.Target); It != Published.end())
      Fallback = &Image.Symbols[It->second];
    else {
      const auto Added =
          llvm::ArrayRef(Image.Symbols).drop_front(OriginalCount);
      const auto Found =
          llvm::lower_bound(Added, D.Target, [](const Symbol &S, va_t Address) {
            return S.Addr < Address;
          });
      if (Found == Added.end() || Found->Addr != D.Target)
        continue;
      Fallback = &*Found;
    }
    if (closedDispatch(Evidence, Owner.Addr, D, *Fallback))
      DeferredSizes.emplace_back(D.Index, D.End - Owner.Addr);
  }
  // These definitions must not become witnesses for other locals.
  ScalarDefinitions Updates;
  if (!Copies.Called.empty() || !CFIBodies.empty()) {
    // Commit only after the whole walk, so a newly named target cannot
    // serve as a premise for its own discovery. Keep addresses ordered.
    auto &Functions = Kernel.EmbeddedFunctionStarts;
    const size_t Initial = Functions.size();
    Remaining = {Evidence.Selectors, Kernel.ReplacementRanges};
    llvm::sort(Copies.Called);
    for (va_t Entry :
         llvm::make_range(Copies.Called.begin(), llvm::unique(Copies.Called))) {
      if (Published.contains(Entry) ||
          (Entry >= CFI.first && Entry < CFI.second) ||
          llvm::binary_search(llvm::ArrayRef(Functions).take_front(Initial),
                              Entry))
        continue;
      const uint32_t Word = readLE<uint32_t>(Image.readVA(Entry, 4));
      if ((Word >> 16) == 0 || isAArch64UnallocatedWord(Word) ||
          Image.DataInCode.contains(Entry))
        continue;
      const auto Known = Copies.Names.lookup(Entry);
      const auto Pos = Definitions.ByAddress.find(Entry);
      if (!Pos)
        continue;
      const auto [Size, Unpatched, IndependentBoundary] = calledExtent(
          Evidence, Definitions, *Pos, Known.empty(), DataPatches, Remaining);
      if (!Known.empty()) {
        if (Size && Unpatched && !Kernel.RoutineABIs.contains(Entry) &&
            (Entry < 4 || !Image.DataInCode.contains(Entry - 4)))
          if (auto D =
                  listUpdate(Image, Kernel, Definitions, Known, Entry, Size))
            Updates.emplace_back(Entry, std::move(*D));
        Image.addSymbol(Known, Entry, Size, true);
      } else {
        bool BTFNamed = false;
        if (Definitions.Types)
          Kernel.EmbeddedTextNames->anyName(*Pos, [&](llvm::StringRef Text,
                                                      bool) {
            uint32_t ID = 0;
            BTFNamed |= !types::btfDefinitionName(*Definitions.Types, Text, &ID)
                             .empty();
            return false;
          });
        if (!Size || (!BTFNamed && !IndependentBoundary &&
                      !hasInteriorControlTransfer(Image, Entry, Size)))
          continue;
        const bool Added = Kernel.EmbeddedTextNames->anyName(
            *Pos, [&](llvm::StringRef Text, bool) {
              Image.addSymbol(Text, Entry, Size, true);
              return true;
            });
        if (!Added)
          continue;
      }
      Functions.push_back(Entry);
    }
    // A direct CFI target need not have an indirect landing pad. Its
    // single .cfi spelling cannot be one of the plain local copies.
    for (const auto &[Entry, Public] : CFIBodies) {
      if (llvm::binary_search(llvm::ArrayRef(Functions).take_front(Initial),
                              Entry))
        continue;
      Image.addSymbol((Public + ".cfi").str(), Entry, 0, true);
      Functions.push_back(Entry);
    }
    if (!CFIBodies.empty())
      std::sort(Functions.begin() + Initial, Functions.end());
    std::inplace_merge(Functions.begin(), Functions.begin() + Initial,
                       Functions.end());
  }
  for (const auto &Item : Destinations)
    if (Item.second.Entry != InvalidVA)
      Kernel.RoutineABIs.try_emplace(Item.second.Entry, Item.second.ABI);
  for (const auto Entry : Implementations)
    if (Kernel.hasEmbeddedFunctionStart(Entry))
      Kernel.RoutineABIs.try_emplace(Entry,
                                     AArch64LinuxRoutineABI::SyscallWrapper);
  bindFrameDefinitions(Image, Kernel, Definitions, FrameCandidates);
  ModuleTypes Exports;
#if defined(NEVERD_ANDROID12_GKI_ABI) || defined(NEVERD_ANDROID12_GKI_BUILD)
  std::vector<LinuxKernelExport> Entries;
#if defined(NEVERD_ANDROID12_GKI_BUILD)
  const bool UseHeaders = UseGKI && ReleaseName == android12::Release &&
                          !Image.IsRelocatable &&
                          Image.BytePatchRanges.empty() && Symbols.LinkText;
#endif
#if defined(NEVERD_ANDROID12_GKI_ABI)
  if (UseGKI)
    Entries = flatKernelExports(Image, Kernel);
#else
  if (UseHeaders)
    Entries = flatKernelExports(Image, Kernel);
#endif
#if defined(NEVERD_ANDROID12_GKI_BUILD)
  if (UseHeaders && android12::HasVersions)
    std::erase_if(
        Entries, [](const auto &E) { return !android12::matchesNamespace(E); });
#endif
#if defined(NEVERD_ANDROID12_GKI_ABI)
  if (!Entries.empty()) {
    static constexpr GKIPrototype ABI[]{
#include "AArch64GKI.inc"
    };
    collectModuleTypes(Image, Kernel, CFI, Published, Exports, Entries, ABI);
  }
#endif
#endif
  // A public slot with a private body adds a reverse mapping whose
  // first address may precede other slots. Range lookup uses slot order.
  if (!Groups.empty() && !llvm::is_sorted(Forwarders))
    llvm::sort(Forwarders);
  for (auto &G : Groups)
    if (!G.Signature)
      G.Signature =
          linuxCFISignature(Image, Kernel, G, Forwarders, Exports, Definitions);
#if defined(NEVERD_ANDROID12_GKI_BUILD)
  if (UseHeaders) {
    // Preserve the image and module ABI proofs. Only an untyped range
    // may use the additional, fully spelled public declarations.
    for (auto &G : Groups)
      if (!G.Signature)
        G.Signature = linuxCFISignature(Image, Kernel, G, Forwarders, Exports,
                                        Definitions, android12::HeaderTypes);
  }
#endif
  // Only the names added by publishAlternativeEntries can be reconsidered.
  // Earlier symbols, including user-supplied names, keep precedence.
  const auto ReservedBody = [&](va_t Entry, size_t Index) {
    const auto It = Published.find(Entry);
    if (It == Published.end())
      return false;
    return !FlatImage || !AlternativeSymbols.contains(It->second) ||
           Image.IsRelocatable || !Image.BytePatchRanges.empty() ||
           !stableAlternativeOwner(Evidence, Image.Symbols[It->second], Index,
                                   DataPatches);
  };
  applyCFITypes(Image, Kernel, Groups, Forwarders, Definitions.ByAddress,
                ReservedBody);
  if (FlatImage && Kernel.Android12 && !Symbols.HasBTFLabel &&
      !Definitions.Types && !Image.IsRelocatable &&
      Image.BytePatchRanges.empty() && !Groups.empty())
    bindCFIFrames(Image, Kernel, Symbols, Definitions, CFIRun, Groups, Syscalls,
                  ReservedBody);
  bindLocalCFITypes(
      Image, Kernel, Groups, Forwarders, Definitions,
      llvm::ArrayRef(Image.Symbols).slice(OriginalCount, RecoveredCount));
#if defined(NEVERD_ANDROID12_GKI_BUILD)
  // Trace declarations can only fill the remaining gaps. They are not
  // CFI witnesses for unrelated functions.
  const bool MatchesConfig = UseHeaders && matchesBuildConfig(Image, Kernel);
  std::vector<SourceMatch> Matches;
  if (UseHeaders) {
    auto Reserved = Published;
    if (MatchesConfig)
      allowAlternativeOwners(Evidence, AlternativeSymbols.Begin,
                             AlternativeSymbols.End, DataPatches, Reserved);
    // Header CRCs bind single exports. Their ABI encodings must never
    // supply independent XML type identities to the group proof above.
    collectModuleTypes(Image, Kernel, CFI, Reserved, Exports, Entries,
                       android12::HeaderTypes);
    // A partial or malformed table leaves the export set unknown. Only a
    // missing table or a complete inventory can rule out an exported name.
    if (MatchesConfig && (Kernel.ExportBoundaries.empty() || !Entries.empty()))
      collectUnversionedTypes(Evidence, Symbols, Entries, Reserved, Exports,
                              Matches);
  }
  if (FlatImage && Excluded.TraceData)
    collectTraceTypes(
        Evidence, Symbols, *Excluded.TraceData, ReleaseName,
        llvm::ArrayRef(Image.Symbols).slice(OriginalCount, RecoveredCount),
        MatchesConfig, Exports);
  if (MatchesConfig) {
    collectSourceLocals(
        Evidence, Definitions.ByAddress, Groups,
        llvm::ArrayRef(Image.Symbols).slice(OriginalCount, RecoveredCount),
        Forwarders, DataPatches, Published, Matches, Masks, Exports);
  }
#endif
#if defined(NEVERD_ANDROID12_GKI_ABI) || defined(NEVERD_ANDROID12_GKI_BUILD)
  if (!Exports.empty())
    applyModuleTypes(Kernel, Exports, ModuleSlots, Forwarders);
#endif
  bindLocalDefinitions(Masks, Evidence, Kernel, Definitions, Locals,
                       DataPatches);
  if (!Updates.empty() || !LoggedHooks.empty()) {
    auto &D = Kernel.ScalarDefinitions;
    const auto PreviousSize = D.size();
    for (auto &Update : Updates)
      D.push_back(std::move(Update));
    for (auto &Hook : LoggedHooks)
      D.push_back(std::move(Hook));
    mergeDefinitions(D, PreviousSize);
  }
  if (FlatImage) {
    const auto Bodies =
        llvm::ArrayRef(Image.Symbols).slice(OriginalCount, RecoveredCount);
    for (const auto &[Entry, D] : Kernel.ScalarDefinitions) {
      if (D.Result.Bytes || D.Parameters.size() != 1 ||
          !D.Parameters.front().Type.Pointer ||
          D.Parameters.front().Name != "discard")
        continue;
      const auto It = llvm::lower_bound(
          Bodies, Entry, [](const Symbol &S, va_t At) { return S.Addr < At; });
      if (It != Bodies.end() && It->Addr == Entry &&
          ignoresContext(Masks, Evidence, *It))
        Kernel.UnusedArgumentRegisters.try_emplace(Entry, 1);
    }
  }
  const auto &Defs = Kernel.ScalarDefinitions;
  std::vector<va_t> Keys;
  TextLabels Declared;
  if (!Forwarders.empty()) {
    Keys.reserve(Defs.size());
    for (const auto &D : Defs)
      Keys.push_back(D.first);
    Declared.build(Keys);
  }
  for (const auto &[Local, Public] : Forwarders) {
    if (Kernel.RoutineABIs.contains(Local) ||
        Kernel.RoutineABIs.contains(Public))
      continue;
    if (Declared.find(Public))
      Kernel.ScalarForwarders.emplace_back(Local, Public);
  }
  if (!llvm::is_sorted(Kernel.ScalarForwarders))
    llvm::sort(Kernel.ScalarForwarders);
  if (FlatImage)
    bindInitcalls(
        Masks, Evidence, Kernel, Symbols, Definitions, Declared, Groups,
        llvm::ArrayRef(Image.Symbols).slice(OriginalCount, RecoveredCount),
        DataPatches);
  // These declarations are local to one address. They must
  // never establish types for other bodies or override prior evidence.
  if (!AddressTypes.empty()) {
    auto &D = Kernel.ScalarDefinitions;
    const size_t Before = D.size();
    for (auto &Pair : AddressTypes) {
      auto Known = llvm::ArrayRef(D).take_front(Before);
      auto It = llvm::lower_bound(
          Known, Pair.first,
          [](const auto &Row, va_t Address) { return Row.first < Address; });
      if ((It == Known.end() || It->first != Pair.first) &&
          !Kernel.RoutineABIs.contains(Pair.first))
        D.push_back(std::move(Pair));
    }
    mergeDefinitions(D, Before);
  }
  Splits.apply(Image);
  for (const auto &[Index, Size] : DeferredSizes)
    Image.Symbols[Index].Size = Size;
  boundBootTransfers(
      Evidence, llvm::MutableArrayRef(Image.Symbols).take_front(OriginalCount),
      DataPatches);
  if (!Definitions.Types)
    for (const auto &[Index, Entry] : llvm::reverse(WithheldMarkers))
      if (!Image.Symbols[Index].Size) {
        Image.Symbols.erase(Image.Symbols.begin() + Index);
        const auto Start = llvm::find(Kernel.EmbeddedFunctionStarts, Entry);
        if (Start != Kernel.EmbeddedFunctionStarts.end())
          Kernel.EmbeddedFunctionStarts.erase(Start);
      }
}

} // namespace neverd::linux_arm64

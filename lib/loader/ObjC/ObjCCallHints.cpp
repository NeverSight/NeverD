#include "neverd/loader/ObjC/ObjCCallHints.h"

#include "../MachO/DarwinRuntimeImport.h"
#include "../MachO/DarwinSourceDeclarations.h"
#include "../MachO/ImmutableNativeFrame.h"
#include "../MachO/SourceLocalCall.h"
#include "../Swift/SwiftMangledClassMethodABI.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/MachO/DarwinImportVeneer.h"
#include "neverd/loader/MachO/DarwinRuntimeCalls.h"
#include "neverd/loader/MachO/SourceRegisterCopy.h"
#include "neverd/loader/ObjC/ObjCBlocks.h"
#include "neverd/loader/ObjC/ObjCClassGetterCalls.h"
#include "neverd/loader/ObjC/ObjCConstantStrings.h"
#include "neverd/loader/ObjC/ObjCFormattedCalls.h"
#include "neverd/loader/ObjC/ObjCSentinelCalls.h"
#include "neverd/loader/ObjC/ObjCSourceDeclarations.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/Swift/SwiftRuntimeCalls.h"
#include "neverd/loader/Swift/SwiftStringCalls.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BranchEncoding.h"

#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>
#include <deque>
#include <optional>
#include <tuple>

namespace neverd {
namespace {

std::string importAt(const BinaryImage &Image, va_t Slot) {
  // The one catalogued optional Darwin call must retain weak linkage. The
  // ordinary import-name path below intentionally rejects every weak import,
  // so recognize this exact contract before entering that strong-only path.
  if (const auto Weak = darwinRuntimeSourceCallHint(Image, Slot);
      Weak && Weak->WeakImport)
    return Weak->TargetName;
  const auto Import = darwinRuntimeImport(Image, Slot);
  if (!Import)
    return {};
  llvm::StringRef Name(*Import);
  Name.consume_front("_");
  if (Name == "objc_msgSend" || Name == "objc_msgSendSuper2" ||
      objcRuntimeSourceCallHint(Image, Slot) ||
      darwinRuntimeSourceCallHint(Image, Slot) ||
      darwinRuntimeFormatDeclaration(Image, Slot) ||
      swiftStringSourceCallHint(Image, Slot) ||
      swiftRuntimeSourceCallHint(Image, Slot))
    return Name.str();
  return {};
}

const uint8_t *code(const BinaryImage &Image, va_t Address, size_t Size) {
  const auto *Section = Image.getSectionFor(Address);
  const auto *Segment = Image.getSegmentFor(Address);
  if (!Section || !Segment || !Section->isExecutable() ||
      !Segment->isExecutable() || Address > InvalidVA - Size ||
      !rangeInBounds(Address - Section->VA, Size, Section->FileSz) ||
      !rangeInBounds(Address - Segment->VA, Size, Segment->FileSz))
    return nullptr;
  return Image.readVA(Address, Size);
}

std::optional<va_t> addSigned(va_t Base, int64_t Offset) {
  if ((Offset < 0 && Base < uint64_t(-Offset)) ||
      (Offset >= 0 && Base > InvalidVA - uint64_t(Offset)))
    return std::nullopt;
  return Offset < 0 ? Base - uint64_t(-Offset) : Base + uint64_t(Offset);
}

std::optional<va_t> adrp(uint32_t Instruction, va_t PC, unsigned Register) {
  if ((Instruction & 0x9f00001f) != (0x90000000u | Register))
    return std::nullopt;
  const uint32_t Imm =
      ((Instruction >> 29) & 3) | (((Instruction >> 5) & 0x7ffff) << 2);
  const int64_t Signed = (Imm & 0x100000) ? int64_t(Imm) - 0x200000 : Imm;
  return addSigned(PC & ~va_t(4095), Signed * 4096);
}

std::optional<va_t> ldrSlot(uint32_t Instruction, va_t Page,
                            unsigned Register) {
  if ((Instruction & 0xffc003ff) != (0xf9400000u | (Register << 5) | Register))
    return std::nullopt;
  return addSigned(Page, ((Instruction >> 10) & 4095) * 8);
}

struct Dispatch {
  std::string Name;
  std::string Selector;
  va_t SelectorSlot = 0;
  va_t ImportSlot = 0;
  bool LoadsSelector = false;
  std::optional<ObjCArgumentTailCall> ArgumentCopy;
};

std::optional<Dispatch> veneerStorage(const BinaryImage &Image, va_t Address) {
  if (Image.Arch == Arch::X64) {
    const auto *Bytes = code(Image, Address, 6);
    if (!Bytes || Bytes[0] != 0xff || Bytes[1] != 0x25)
      return std::nullopt;
    auto Slot = addSigned(Address + 6,
                          int32_t(llvm::support::endian::read32le(Bytes + 2)));
    return Slot ? std::optional<Dispatch>({{}, {}, 0, *Slot}) : std::nullopt;
  }
  if (Image.Arch != Arch::AArch64)
    return std::nullopt;
  const auto *Bytes = code(Image, Address, 12);
  if (!Bytes)
    return std::nullopt;
  auto Word = [&](unsigned I) {
    return llvm::support::endian::read32le(Bytes + I * 4);
  };
  Dispatch Result;
  // ld's selector-specific stubs load x1, then perform the ordinary import
  // veneer. Symbols are deliberately irrelevant, so stripped stubs work too.
  if (auto Page = adrp(Word(0), Address, 1)) {
    auto Slot = ldrSlot(Word(1), *Page, 1);
    if (!Slot)
      return std::nullopt;
    auto Reference = Image.ObjCSourceReferences.find(*Slot);
    if (Reference == Image.ObjCSourceReferences.end() ||
        Reference->second.TheKind != ObjCSourceReference::Kind::Selector ||
        Reference->second.Size != 8)
      return std::nullopt;
    Result.Selector = Reference->second.Name;
    Result.SelectorSlot = *Slot;
    Result.LoadsSelector = true;
    Address += 8;
    Bytes = code(Image, Address, 12);
    if (!Bytes)
      return std::nullopt;
  }
  auto Page = adrp(Word(0), Address, 16);
  auto Slot = Page ? ldrSlot(Word(1), *Page, 16) : std::nullopt;
  if (!Slot || Word(2) != 0xd61f0200u) // BR x16
    return std::nullopt;
  Result.ImportSlot = *Slot;
  return Result;
}

std::optional<Dispatch> veneer(const BinaryImage &Image, va_t Address) {
  auto Result = veneerStorage(Image, Address);
  if (!Result)
    return std::nullopt;
  Result->Name = importAt(Image, Result->ImportSlot);
  // A selector-loading veneer only has a proven ABI for message dispatch.
  if (Result->SelectorSlot && Result->Name != "objc_msgSend" &&
      Result->Name != "objc_msgSendSuper2")
    return std::nullopt;
  return Result->Name.empty() ? std::nullopt : Result;
}

struct BlockIdentity {
  va_t CopySite = 0, Descriptor = 0, Invoke = 0;
  uint32_t Flags = 0;
  bool operator==(const BlockIdentity &) const = default;
};

struct Value {
  enum class Kind {
    Number,
    NumberSet,
    Selector,
    Import,
    ImportedObject,
    Receiver,
    IvarOffset,
    FieldAddress,
    Frame,
    BlockIsa,
    ImageBytes,
    CopiedBlock,
    BlockInvoke,
    BlockContext,
    SourceParameter,
    FastEnumItems,
    FastEnumScaledIndex,
    FastEnumElementAddress
  };
  Kind TheKind = Kind::Number;
  uint64_t Number = 0;
  std::string Name;
  std::optional<ObjCReceiverTypeHint> Object;
  std::optional<BlockIdentity> Block;
  va_t SourceMethodEntry = 0;
  SourceABIValueLocation SourceLocation;
  bool SourceConsumedAsObject = false;
  std::vector<uint64_t> AlternativeNumbers;
  bool operator==(const Value &Other) const {
    return std::tie(TheKind, Number, Name, Object, Block, SourceMethodEntry,
                    SourceLocation.Kind, SourceLocation.RegisterOffset,
                    SourceLocation.EntryStackOffset, SourceLocation.ValueBytes,
                    SourceLocation.ExtendTo32Bits, SourceConsumedAsObject,
                    AlternativeNumbers) ==
           std::tie(Other.TheKind, Other.Number, Other.Name, Other.Object,
                    Other.Block, Other.SourceMethodEntry,
                    Other.SourceLocation.Kind,
                    Other.SourceLocation.RegisterOffset,
                    Other.SourceLocation.EntryStackOffset,
                    Other.SourceLocation.ValueBytes,
                    Other.SourceLocation.ExtendTo32Bits,
                    Other.SourceConsumedAsObject, Other.AlternativeNumbers);
  }
};

std::optional<Value> mergeNumberCandidates(const Value &Left,
                                           const Value &Right) {
  const auto IsNumber = [](const Value &Candidate) {
    return Candidate.TheKind == Value::Kind::Number ||
           Candidate.TheKind == Value::Kind::NumberSet;
  };
  if (!IsNumber(Left) || !IsNumber(Right))
    return std::nullopt;
  std::vector<uint64_t> Candidates{Left.Number, Right.Number};
  Candidates.insert(Candidates.end(), Left.AlternativeNumbers.begin(),
                    Left.AlternativeNumbers.end());
  Candidates.insert(Candidates.end(), Right.AlternativeNumbers.begin(),
                    Right.AlternativeNumbers.end());
  llvm::sort(Candidates);
  Candidates.erase(std::unique(Candidates.begin(), Candidates.end()),
                   Candidates.end());
  if (Candidates.empty() ||
      Candidates.size() > ::neverd::limits::loader::
                              kObjCCallHintsMergeNumberCandidatesSizeLimit)
    return std::nullopt;
  Value Result;
  Result.TheKind =
      Candidates.size() == 1 ? Value::Kind::Number : Value::Kind::NumberSet;
  Result.Number = Candidates.front();
  Result.AlternativeNumbers.assign(Candidates.begin() + 1, Candidates.end());
  return Result;
}
using Key = std::tuple<VnodeSpace, uint64_t, uint16_t>;
Key key(const NdVar &V) { return {V.Space, V.Offset, V.Size}; }

bool fitsUnsignedValue(uint64_t Value, unsigned Bytes) {
  return Bytes && Bytes <= 8 &&
         (Bytes == 8 || Value < (UINT64_C(1) << (Bytes * 8)));
}

struct LocalResultUse {
  SourceABIValueLocation Location;
  std::optional<NdTypeKind> TypeKind;
};

std::optional<LocalResultUse>
localResultUse(const LowFunc &Function, size_t InitialBlock, size_t CallIndex,
               const TargetRegInfo &TRI, const BinaryImage &Image) {
  struct Alias {
    NdVar Value;
    uint16_t SourceOffset = 0;
  };
  auto Overlap = [](const NdVar &A, const NdVar &B) {
    return A.Space == VnodeSpace::REG && B.Space == VnodeSpace::REG && A.Size &&
           B.Size && A.Offset < B.Offset + B.Size &&
           B.Offset < A.Offset + A.Size;
  };
  auto KnownCallSignature =
      [&](const LowOp &Op) -> std::optional<SourceFunctionTypeHint> {
    if (Op.Opcode != NdOp::CALL || !Op.NumInputs ||
        Op.Inputs[0].Space != VnodeSpace::CONST)
      return std::nullopt;
    if (const auto CompilerRT =
            darwinCompilerRTSourceCallHint(Image, Op.Inputs[0].Offset))
      return CompilerRT->Signature;
    const auto Target = veneer(Image, Op.Inputs[0].Offset);
    if (!Target)
      return std::nullopt;
    if (Target->Name == "objc_msgSend" && !Target->Selector.empty())
      return objcSelectorSourceTypeHint(Image, Target->Selector);
    for (auto Hint : {objcRuntimeSourceCallHint(Image, Target->ImportSlot),
                      swiftRuntimeSourceCallHint(Image, Target->ImportSlot),
                      darwinRuntimeSourceCallHint(Image, Target->ImportSlot),
                      swiftStringSourceCallHint(Image, Target->ImportSlot)})
      if (Hint)
        return Hint->Signature;
    return std::nullopt;
  };
  std::map<int, size_t> Blocks;
  for (size_t I = 0; I < Function.Blocks.size(); ++I)
    if (!Blocks.emplace(Function.Blocks[I].Id, I).second)
      return std::nullopt;
  if (InitialBlock >= Function.Blocks.size())
    return std::nullopt;
  auto Scan = [&](SourceABICarrierKind Kind, uint64_t Begin,
                  uint16_t FullWidth) -> std::optional<LocalResultUse> {
    if (!FullWidth)
      return std::nullopt;
    struct State {
      size_t Block = 0;
      size_t FirstOp = 0;
      std::vector<Alias> Aliases;
    };
    std::vector<State> Work{
        {InitialBlock, CallIndex + 1, {{NdVar::reg(Begin, FullWidth), 0}}}};
    using AliasKey = std::tuple<uint64_t, uint16_t, uint16_t>;
    std::set<std::tuple<size_t, size_t, std::vector<AliasKey>>> Seen;
    std::optional<LocalResultUse> Result;
    bool Ambiguous = false;
    size_t Budget = ::neverd::limits::loader::kObjCCallHintsScanBudget;
    auto Observe = [&](LocalResultUse Use) {
      const auto Same = [](const LocalResultUse &A, const LocalResultUse &B) {
        return A.Location.Kind == B.Location.Kind &&
               A.Location.RegisterOffset == B.Location.RegisterOffset &&
               A.Location.ValueBytes == B.Location.ValueBytes &&
               A.TypeKind == B.TypeKind;
      };
      if (Result && !Same(*Result, Use))
        Ambiguous = true;
      else if (!Result)
        Result = std::move(Use);
    };
    while (!Work.empty() && !Ambiguous) {
      auto Current = std::move(Work.back());
      Work.pop_back();
      if (!Budget-- || Current.Block >= Function.Blocks.size())
        return std::nullopt;
      std::vector<AliasKey> Keys;
      for (const auto &Alias : Current.Aliases)
        Keys.emplace_back(Alias.Value.Offset, Alias.Value.Size,
                          Alias.SourceOffset);
      llvm::sort(Keys);
      Keys.erase(std::unique(Keys.begin(), Keys.end()), Keys.end());
      if (!Seen.emplace(Current.Block, Current.FirstOp, std::move(Keys)).second)
        continue;
      const auto &Block = Function.Blocks[Current.Block];
      bool Used = false;
      for (size_t I = Current.FirstOp; I < Block.Ops.size() && !Used; ++I) {
        const auto &Op = Block.Ops[I];
        const bool Copy = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                          Op.Output.Space == VnodeSpace::REG;
        std::optional<Alias> Copied;
        if (Copy)
          for (const auto &Alias : Current.Aliases)
            if (Op.Inputs[0].Space == VnodeSpace::REG &&
                Op.Inputs[0].Offset == Alias.Value.Offset &&
                Op.Inputs[0].Size == Alias.Value.Size) {
              Copied = Alias;
              break;
            }
        for (uint8_t J = 0; J < Op.NumInputs && !Used; ++J) {
          const auto &Input = Op.Inputs[J];
          for (const auto &Alias : Current.Aliases) {
            if (!Overlap(Input, Alias.Value) || (Copied && J == 0))
              continue;
            const uint64_t AliasBegin =
                std::max<uint64_t>(Input.Offset, Alias.Value.Offset);
            const uint64_t AliasEnd =
                std::min<uint64_t>(Input.Offset + Input.Size,
                                   Alias.Value.Offset + Alias.Value.Size);
            LocalResultUse Use;
            Use.Location.Kind = Kind;
            Use.Location.RegisterOffset =
                Begin + Alias.SourceOffset + (AliasBegin - Alias.Value.Offset);
            Use.Location.ValueBytes =
                static_cast<uint16_t>(AliasEnd - AliasBegin);
            Observe(std::move(Use));
            Used = true;
            break;
          }
        }
        if (Used)
          break;
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
            Op.Opcode == NdOp::INTRINSIC) {
          const auto Signature = KnownCallSignature(Op);
          if (!Signature)
            return std::nullopt;
          std::optional<LocalResultUse> ArgumentUse;
          for (const auto &Parameter : sourceABIParameters(*Signature)) {
            const auto &Location = Parameter.Location;
            if (Location.Kind != SourceABICarrierKind::IntegerRegister &&
                Location.Kind != SourceABICarrierKind::FloatingRegister)
              continue;
            for (const auto &Alias : Current.Aliases) {
              if (Alias.Value.Offset != Location.RegisterOffset ||
                  Alias.Value.Size < Location.ValueBytes ||
                  Alias.SourceOffset > FullWidth - Location.ValueBytes)
                continue;
              if (!Parameter.Type ||
                  (Parameter.Type->Kind != NdTypeKind::Int &&
                   Parameter.Type->Kind != NdTypeKind::Ptr &&
                   Parameter.Type->Kind != NdTypeKind::Float) ||
                  ArgumentUse)
                return std::nullopt;
              ArgumentUse = LocalResultUse{
                  {Kind, Begin + Alias.SourceOffset, 0, Location.ValueBytes},
                  Parameter.Type->Kind};
            }
          }
          if (ArgumentUse) {
            Observe(std::move(*ArgumentUse));
            Used = true;
            break;
          }
          for (auto It = Current.Aliases.begin();
               It != Current.Aliases.end();) {
            const auto Preserved =
                TRI.callPreservedPrefixSize(It->Value.Offset, It->Value.Size);
            if (!Preserved)
              It = Current.Aliases.erase(It);
            else {
              It->Value.Size = Preserved;
              ++It;
            }
          }
        }
        if (Op.Output.Space == VnodeSpace::REG && Op.Output.Size)
          std::erase_if(Current.Aliases, [&](const Alias &Alias) {
            return Overlap(Op.Output, Alias.Value);
          });
        if (Copied && Op.Output.Size == Copied->Value.Size)
          Current.Aliases.push_back({Op.Output, Copied->SourceOffset});
        if (Current.Aliases.empty())
          break;
      }
      if (Used || Current.Aliases.empty())
        continue;
      for (int Successor : Block.Succs) {
        const auto Found = Blocks.find(Successor);
        if (Found == Blocks.end())
          return std::nullopt;
        const auto &Child = Function.Blocks[Found->second];
        if (!llvm::is_contained(Child.Preds, Block.Id))
          return std::nullopt;
        Work.push_back({Found->second, 0, Current.Aliases});
      }
    }
    return Ambiguous ? std::nullopt : Result;
  };
  const auto Integer = Scan(SourceABICarrierKind::IntegerRegister,
                            TRI.IntReturnReg, TRI.FullRegWidth);
  const auto FPWidth = !TRI.hasFPReturnReg() ? 0
                       : TRI.FPABIRegWidth
                           ? TRI.FPABIRegWidth
                           : TRI.maxRegisterWidth(TRI.FPReturnReg);
  const auto Floating =
      Scan(SourceABICarrierKind::FloatingRegister, TRI.FPReturnReg, FPWidth);
  return Integer && Floating ? std::nullopt : Integer ? Integer : Floating;
}

std::optional<Value> adjustedFrame(Value Base, uint64_t Amount, bool Subtract) {
  const auto Delta = static_cast<int64_t>(Amount);
  if (Delta < -::neverd::limits::loader::kObjCCallHintsFrameOffsetLimit ||
      Delta > ::neverd::limits::loader::kObjCCallHintsFrameOffsetLimit)
    return std::nullopt;
  const auto Offset =
      static_cast<int64_t>(Base.Number) + (Subtract ? -Delta : Delta);
  if (Offset < -::neverd::limits::loader::kObjCCallHintsFrameOffsetLimit ||
      Offset > ::neverd::limits::loader::kObjCCallHintsFrameOffsetLimit)
    return std::nullopt;
  Base.Number = static_cast<uint64_t>(Offset);
  return Base;
}

struct CallFacts {
  std::map<Key, Value> Values;
  std::map<std::pair<int64_t, unsigned>, Value> FrameSlots;
  // Receiver, selector and declared source-parameter identities need less frame
  // knowledge than block construction does.  A pointer to a higher-addressed
  // frame object cannot reach storage wholly below that object's base through
  // the source ABI without a backwards/out-of-object access.  Keep those
  // lower spills while ordinary FrameSlots retain the stricter whole-frame
  // escape rule.
  std::map<std::pair<int64_t, unsigned>, Value> TypedFrameSlots;
  // A compiler-declared T ** argument initialized from nil gives the pointed
  // frame word a stable Objective-C source type after the call. The value may
  // change through the escaped pointer, but every conforming write retains T.
  std::map<std::pair<int64_t, unsigned>, Value> DeclaredObjectFrameSlots;
  // countByEnumeratingWithState: writes its items pointer into the caller's
  // NSFastEnumerationState. Only an authenticated, typed enumerator can add
  // an element declaration; arbitrary frame loads never acquire one.
  std::map<std::pair<int64_t, unsigned>, ObjCReceiverTypeHint> FastEnumItems;
  // A direct nil store after the frame has escaped remains exact until the
  // next call boundary. This lets a following typed out call re-establish its
  // declared object class without reviving general escaped frame contents.
  std::set<std::pair<int64_t, unsigned>> FreshNilFrameSlots;
  std::optional<int64_t> EscapedTypedFrameFloor;
  bool TypedFrameFullyEscaped = false;
  // Exact values are must facts. Pointer-derived bytes are may facts: a
  // conflicting predecessor or partial alias must not erase a possible escape.
  std::set<std::pair<VnodeSpace, uint64_t>> FrameBytes;
  bool FrameEscaped = false;

  bool operator==(const CallFacts &) const = default;

  bool mayBeFrame(const NdVar &V) const {
    if (!V.Size || V.isConst())
      return false;
    const auto It = FrameBytes.lower_bound({V.Space, V.Offset});
    return It != FrameBytes.end() && It->first == V.Space &&
           It->second - V.Offset < V.Size;
  }

  bool writeFrameBytes(const NdVar &V, bool Tainted) {
    if (!V.Size)
      return true;
    if (V.Offset > InvalidVA - V.Size ||
        V.Size >
            ::neverd::limits::loader::kObjCCallHintsWriteFrameBytesVSizeLimit)
      return false;
    FrameBytes.erase(FrameBytes.lower_bound({V.Space, V.Offset}),
                     FrameBytes.lower_bound({V.Space, V.Offset + V.Size}));
    if (Tainted)
      for (unsigned I = 0; I < V.Size; ++I)
        FrameBytes.emplace(V.Space, V.Offset + I);
    return FrameBytes.size() <=
           ::neverd::limits::loader::kObjCCallHintsWriteFrameBytesSizeLimit;
  }

  void escapeFrame() {
    FrameEscaped = true;
    FrameSlots.clear();
  }

  bool typedFrameRangePrivate(int64_t Offset, unsigned Size) const {
    if (TypedFrameFullyEscaped || !Size || Offset > INT64_MAX - Size)
      return false;
    return !EscapedTypedFrameFloor ||
           Offset + static_cast<int64_t>(Size) <= *EscapedTypedFrameFloor;
  }

  void invalidateTypedFrameRange(int64_t Offset, unsigned Size) {
    for (auto It = FastEnumItems.begin(); It != FastEnumItems.end();)
      if (It->first.first < Offset + Size &&
          Offset < It->first.first + It->first.second)
        It = FastEnumItems.erase(It);
      else
        ++It;
    for (auto It = TypedFrameSlots.begin(); It != TypedFrameSlots.end();)
      if (It->first.first < Offset + Size &&
          Offset < It->first.first + It->first.second)
        It = TypedFrameSlots.erase(It);
      else
        ++It;
    for (auto It = DeclaredObjectFrameSlots.begin();
         It != DeclaredObjectFrameSlots.end();)
      if (It->first.first < Offset + Size &&
          Offset < It->first.first + It->first.second)
        It = DeclaredObjectFrameSlots.erase(It);
      else
        ++It;
    for (auto It = FreshNilFrameSlots.begin(); It != FreshNilFrameSlots.end();)
      if (It->first < Offset + Size && Offset < It->first + It->second)
        It = FreshNilFrameSlots.erase(It);
      else
        ++It;
  }

  void escapeTypedFrame() {
    TypedFrameFullyEscaped = true;
    EscapedTypedFrameFloor.reset();
    TypedFrameSlots.clear();
    DeclaredObjectFrameSlots.clear();
    FreshNilFrameSlots.clear();
    FastEnumItems.clear();
  }

  void escapeTypedFrameFrom(const std::optional<Value> &Address) {
    if (!Address || Address->TheKind != Value::Kind::Frame) {
      escapeTypedFrame();
      return;
    }
    const auto Offset = static_cast<int64_t>(Address->Number);
    for (auto It = DeclaredObjectFrameSlots.begin();
         It != DeclaredObjectFrameSlots.end();)
      if (It->first.first > INT64_MAX - It->first.second ||
          It->first.first + static_cast<int64_t>(It->first.second) > Offset)
        It = DeclaredObjectFrameSlots.erase(It);
      else
        ++It;
    if (!EscapedTypedFrameFloor || Offset < *EscapedTypedFrameFloor)
      EscapedTypedFrameFloor = Offset;
    for (auto It = TypedFrameSlots.begin(); It != TypedFrameSlots.end();)
      if (!typedFrameRangePrivate(It->first.first, It->first.second))
        It = TypedFrameSlots.erase(It);
      else
        ++It;
  }

  void forgetCopiedBlocks() {
    for (auto It = Values.begin(); It != Values.end();)
      if (It->second.Block)
        It = Values.erase(It);
      else
        ++It;
    for (auto It = FrameSlots.begin(); It != FrameSlots.end();)
      if (It->second.Block)
        It = FrameSlots.erase(It);
      else
        ++It;
  }

  void invalidateFrameRange(int64_t Offset, unsigned Size) {
    for (auto It = FrameSlots.begin(); It != FrameSlots.end();)
      if (It->first.first < Offset + Size &&
          Offset < It->first.first + It->first.second)
        It = FrameSlots.erase(It);
      else
        ++It;
  }

  void merge(const CallFacts &Other, const BinaryImage &Image) {
    auto MergeReceiver = [&](Value &Left, const Value &Right) {
      if (Left == Right)
        return true;
      const auto Ordinary = [](const Value &V) {
        return (V.TheKind == Value::Kind::Receiver ||
                V.TheKind == Value::Kind::SourceParameter) &&
               V.Object && !V.Block;
      };
      if (!Ordinary(Left) || !Ordinary(Right))
        return false;
      auto Merged =
          objcMergeReceiverTypeHints(Image, *Left.Object, *Right.Object);
      if (!Merged)
        return false;
      Left = Value{Value::Kind::Receiver, 0, {}, std::move(Merged)};
      return true;
    };
    // A lost alias must not survive elsewhere as a supposedly private copied
    // block. Drop this family on any inconsistent reaching alias, including
    // an alias present on only one predecessor.
    auto ConflictingBlocks = [](const auto &A, const auto &B) {
      for (const auto &[K, V] : A) {
        const auto Found = B.find(K);
        if (V.Block && (Found == B.end() || !(V == Found->second)))
          return true;
      }
      return false;
    };
    const bool LostBlockAlias =
        ConflictingBlocks(Values, Other.Values) ||
        ConflictingBlocks(Other.Values, Values) ||
        ConflictingBlocks(FrameSlots, Other.FrameSlots) ||
        ConflictingBlocks(Other.FrameSlots, FrameSlots);
    for (auto It = Values.begin(); It != Values.end();) {
      const auto Found = Other.Values.find(It->first);
      if (Found == Other.Values.end()) {
        It = Values.erase(It);
        continue;
      }
      if (!(It->second == Found->second)) {
        if (auto Merged = mergeNumberCandidates(It->second, Found->second)) {
          It->second = std::move(*Merged);
          ++It;
          continue;
        }
        if (MergeReceiver(It->second, Found->second)) {
          ++It;
          continue;
        }
      }
      if (!(It->second == Found->second))
        It = Values.erase(It);
      else
        ++It;
    }
    FrameBytes.insert(Other.FrameBytes.begin(), Other.FrameBytes.end());
    for (auto It = FastEnumItems.begin(); It != FastEnumItems.end();) {
      const auto Found = Other.FastEnumItems.find(It->first);
      if (Found == Other.FastEnumItems.end() || !(Found->second == It->second))
        It = FastEnumItems.erase(It);
      else
        ++It;
    }
    for (auto It = FreshNilFrameSlots.begin(); It != FreshNilFrameSlots.end();)
      if (!Other.FreshNilFrameSlots.count(*It))
        It = FreshNilFrameSlots.erase(It);
      else
        ++It;
    auto MergeDeclaredObject = [](Value &Left, const Value &Right) {
      if (Left == Right)
        return true;
      if (Left.TheKind != Value::Kind::Receiver ||
          Right.TheKind != Value::Kind::Receiver || !Left.Object ||
          !Right.Object ||
          Left.Object->Origin !=
              ObjCReceiverTypeHint::OriginKind::OutParameter ||
          Right.Object->Origin !=
              ObjCReceiverTypeHint::OriginKind::OutParameter ||
          Left.Object->ClassName != Right.Object->ClassName ||
          Left.Object->IsClassMethod != Right.Object->IsClassMethod ||
          Left.Object->Steps != Right.Object->Steps)
        return false;
      auto Roots = Left.Object->OutParameters;
      Roots.insert(Roots.end(), Right.Object->OutParameters.begin(),
                   Right.Object->OutParameters.end());
      llvm::sort(Roots);
      Roots.erase(std::unique(Roots.begin(), Roots.end()), Roots.end());
      if (Roots.empty() || Roots.size() > 8)
        return false;
      Left.Object->Address = Roots.front().Address;
      Left.Object->OutParameters = std::move(Roots);
      return true;
    };
    for (auto It = DeclaredObjectFrameSlots.begin();
         It != DeclaredObjectFrameSlots.end();) {
      const auto Found = Other.DeclaredObjectFrameSlots.find(It->first);
      if (Found == Other.DeclaredObjectFrameSlots.end() ||
          !MergeDeclaredObject(It->second, Found->second))
        It = DeclaredObjectFrameSlots.erase(It);
      else
        ++It;
    }
    TypedFrameFullyEscaped |= Other.TypedFrameFullyEscaped;
    if (Other.EscapedTypedFrameFloor &&
        (!EscapedTypedFrameFloor ||
         *Other.EscapedTypedFrameFloor < *EscapedTypedFrameFloor))
      EscapedTypedFrameFloor = Other.EscapedTypedFrameFloor;
    if (TypedFrameFullyEscaped) {
      EscapedTypedFrameFloor.reset();
      TypedFrameSlots.clear();
    } else {
      for (auto It = TypedFrameSlots.begin(); It != TypedFrameSlots.end();) {
        const auto Found = Other.TypedFrameSlots.find(It->first);
        if (Found == Other.TypedFrameSlots.end() ||
            !MergeReceiver(It->second, Found->second) ||
            !typedFrameRangePrivate(It->first.first, It->first.second))
          It = TypedFrameSlots.erase(It);
        else
          ++It;
      }
    }
    if (FrameEscaped || Other.FrameEscaped) {
      escapeFrame();
      if (LostBlockAlias)
        forgetCopiedBlocks();
      return;
    }
    for (auto It = FrameSlots.begin(); It != FrameSlots.end();) {
      const auto Found = Other.FrameSlots.find(It->first);
      if (Found == Other.FrameSlots.end() ||
          !MergeReceiver(It->second, Found->second))
        It = FrameSlots.erase(It);
      else
        ++It;
    }
    if (LostBlockAlias)
      forgetCopiedBlocks();
  }
};

std::optional<ObjCReceiverTypeHint> receiver(const Value &V) {
  return V.TheKind == Value::Kind::Receiver ||
                 V.TheKind == Value::Kind::SourceParameter
             ? V.Object
             : std::nullopt;
}

bool isObjCInitFamily(llvm::StringRef Selector) {
  if (!Selector.consume_front("init"))
    return false;
  return Selector.empty() || Selector.front() < 'a' || Selector.front() > 'z';
}

bool strongObjCMessageImport(const BinaryImage &Image, va_t Slot) {
  const auto Bind = Image.DyldBindSlots.find(Slot);
  return Bind != Image.DyldBindSlots.end() &&
         Bind->second.Name == "_objc_msgSend" && !Bind->second.Addend &&
         !Bind->second.WeakImport &&
         Bind->second.Module == "/usr/lib/libobjc.A.dylib" &&
         std::find(Image.DynInfo.NeededLibs.begin(),
                   Image.DynInfo.NeededLibs.end(),
                   Bind->second.Module) != Image.DynInfo.NeededLibs.end();
}

std::optional<SourceCallTypeHint>
objcReleaseTailSourceCallHint(const BinaryImage &Image, va_t Address) {
  // An outlined release may take its object from a nonvolatile register.
  // Authenticate the complete local bridge instead of assigning it a normal
  // x0 entry ABI or relying on an OUTLINED_FUNCTION symbol spelling.
  if (Image.Format != BinaryFormat::MachO || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits64 || Image.Arch != Arch::AArch64 ||
      Address % 4 || Image.ImportPtrSlots.count(Address) ||
      Image.ImportStorageSlots.count(Address) ||
      Image.DyldBindSlots.count(Address) ||
      Image.ConflictingImportStorageSlots.count(Address))
    return std::nullopt;
  const auto Bytes = readImmutableCodeBytes(Image, Address, 8);
  if (!Bytes)
    return std::nullopt;
  const auto Move = llvm::support::endian::read32le(Bytes->data());
  const auto Branch = llvm::support::endian::read32le(Bytes->data() + 4);
  const unsigned Register = (Move >> 16) & 31;
  if ((Move & 0xffe0ffffu) != 0xaa0003e0u || Register < 19 || Register > 28 ||
      (Branch & 0xfc000000u) != 0x14000000u ||
      !sourceLocalLeafRange(Image, Address, 8))
    return std::nullopt;
  const auto Target = branch::a64BranchTarget(Branch, Address + 4);
  const auto Slot =
      Target ? darwinImportVeneerSlot(Image, *Target) : std::nullopt;
  if (!Slot)
    return std::nullopt;
  const auto Bind = Image.DyldBindSlots.find(*Slot);
  if (Bind == Image.DyldBindSlots.end() ||
      Bind->second.Name != "_objc_release" || Bind->second.Addend ||
      Bind->second.WeakImport ||
      Bind->second.Module != "/usr/lib/libobjc.A.dylib" ||
      std::find(Image.DynInfo.NeededLibs.begin(),
                Image.DynInfo.NeededLibs.end(),
                Bind->second.Module) == Image.DynInfo.NeededLibs.end())
    return std::nullopt;
  auto Result = objcRuntimeSourceCallHint(Image, *Slot);
  if (!Result || Result->TargetName != "objc_release" ||
      Result->Signature.Parameters.size() != 1 ||
      Result->Signature.Parameters[0].Location.Kind !=
          SourceABICarrierKind::IntegerRegister ||
      Result->Signature.Parameters[0].Location.RegisterOffset != a64reg::X0 ||
      Result->Signature.Parameters[0].Location.ValueBytes != 8)
    return std::nullopt;
  Result->TargetAddress = Address;
  Result->Signature.Parameters[0].Location.RegisterOffset = Register * 8;
  std::string Error;
  return validateSourceABI(Result->Signature, Error) ? Result : std::nullopt;
}
} // namespace

std::optional<va_t> darwinImportVeneerSlot(const BinaryImage &Image,
                                           va_t Address) {
  if (Image.Format != BinaryFormat::MachO || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits64 ||
      (Image.Arch != Arch::AArch64 && Image.Arch != Arch::X64) ||
      (Image.Arch == Arch::AArch64 && Address % 4) ||
      !readImmutableCodeBytes(Image, Address,
                              Image.Arch == Arch::AArch64 ? 12 : 6))
    return std::nullopt;
  const auto Target = veneerStorage(Image, Address);
  return Target && !Target->LoadsSelector
             ? std::optional<va_t>(Target->ImportSlot)
             : std::nullopt;
}

std::optional<SourceCallTypeHint>
objcRuntimeSourceCallHint(const BinaryImage &Image, va_t ImportSlot) {
  const auto Import = darwinRuntimeImport(Image, ImportSlot);
  if (!Import)
    return objcReleaseTailSourceCallHint(Image, ImportSlot);
  llvm::StringRef Name(*Import);
  if (!Name.consume_front("_"))
    return std::nullopt;
  std::optional<unsigned> ArgumentRegister;
  llvm::StringRef Canonical = Name;
  for (llvm::StringRef Operation : {"objc_retain", "objc_release"}) {
    if (!Name.starts_with((Operation + "_x").str()))
      continue;
    const auto Suffix = Name.drop_front(Operation.size() + 2);
    unsigned Register;
    if (Image.Arch != Arch::AArch64 || Suffix.getAsInteger(10, Register) ||
        Suffix != std::to_string(Register) ||
        !(Register <= 15 || (Register >= 19 && Register <= 28)))
      return std::nullopt;
    Canonical = Operation;
    ArgumentRegister = Register;
  }
  SourceCallTypeHint Result;
  Result.CallKind = SourceCallTypeHint::Kind::ObjCRuntimeCall;
  Result.TargetAddress = ImportSlot;
  Result.TargetName = Canonical.str();
  auto &Signature = Result.Signature;
  Signature.Origin = SourceFunctionTypeHint::OriginKind::ObjCRuntime;
  const auto Object = NdType::makePtr(NdType::makeVoid());
  const auto Slot = NdType::makePtr(Object);
  // These ARC runtime contracts return their argument, including nil.
  // https://clang.llvm.org/docs/AutomaticReferenceCounting.html#runtime-support
  const bool ReturnsArgument =
      Canonical == "objc_retain" || Canonical == "objc_autorelease" ||
      Canonical == "objc_autoreleaseReturnValue" ||
      Canonical == "objc_retainAutorelease" ||
      Canonical == "objc_retainAutoreleaseReturnValue" ||
      Canonical == "objc_retainAutoreleasedReturnValue" ||
      Canonical == "objc_unsafeClaimAutoreleasedReturnValue";
  if (ReturnsArgument || Canonical == "objc_retainBlock" ||
      Canonical == "objc_alloc" || Canonical == "objc_allocWithZone" ||
      Canonical == "objc_alloc_init" || Canonical == "objc_opt_new" ||
      Canonical == "objc_opt_self" || Canonical == "objc_opt_class") {
    Signature.ReturnType = Object;
    Signature.Parameters = {{"object", Object}};
  } else if (Canonical == "objc_release" ||
             Canonical == "objc_autoreleasePoolPop") {
    Signature.ReturnType = NdType::makeVoid();
    Signature.Parameters = {{"object", Object}};
  } else if (Canonical == "objc_autoreleasePoolPush") {
    Signature.ReturnType = Object;
  } else if (Canonical == "objc_opt_isKindOfClass" ||
             Canonical == "objc_opt_respondsToSelector") {
    const auto Bind = Image.DyldBindSlots.find(ImportSlot);
    if (Bind == Image.DyldBindSlots.end() ||
        Bind->second.Module != "/usr/lib/libobjc.A.dylib")
      return std::nullopt;
    // These runtime queries return BOOL and preserve custom overrides.
    // https://github.com/apple-oss-distributions/objc4/blob/main/runtime/objc-internal.h
    // Carry its byte unchanged. ARM64 BOOL is unsigned and extends to W0;
    // x86_64 defines only AL, with signed/boolean conversions in the caller.
    Signature.ReturnType = NdType::makeInt(1, false);
    Signature.Parameters = {{"object", Object}, {"query", Object}};
  } else if (Canonical == "objc_storeStrong" || Canonical == "objc_storeWeak" ||
             Canonical == "objc_initWeak") {
    Signature.ReturnType =
        Canonical == "objc_storeStrong" ? NdType::makeVoid() : Object;
    Signature.Parameters = {{"slot", Slot}, {"object", Object}};
  } else if (Canonical == "objc_loadWeak" ||
             Canonical == "objc_loadWeakRetained" ||
             Canonical == "objc_destroyWeak") {
    Signature.ReturnType =
        Canonical == "objc_destroyWeak" ? NdType::makeVoid() : Object;
    Signature.Parameters = {{"slot", Slot}};
  } else if (Canonical == "objc_copyWeak" || Canonical == "objc_moveWeak") {
    Signature.ReturnType = NdType::makeVoid();
    Signature.Parameters = {{"destination", Slot}, {"source", Slot}};
  } else if (Canonical == "objc_getAssociatedObject") {
    Signature.ReturnType = Object;
    Signature.Parameters = {{"object", Object}, {"key", Object}};
  } else if (Canonical == "objc_setAssociatedObject") {
    Signature.ReturnType = NdType::makeVoid();
    Signature.Parameters = {{"object", Object},
                            {"key", Object},
                            {"value", Object},
                            {"policy", NdType::makeInt(8, false)}};
  } else if (Canonical == "objc_removeAssociatedObjects" ||
             Canonical == "objc_enumerationMutation") {
    Signature.ReturnType = NdType::makeVoid();
    Signature.Parameters = {{"object", Object}};
  } else if (Canonical == "objc_terminate") {
    const auto Bind = Image.DyldBindSlots.find(ImportSlot);
    if (Bind == Image.DyldBindSlots.end() ||
        Bind->second.Module != "/usr/lib/libobjc.A.dylib" ||
        std::find(Image.DynInfo.NeededLibs.begin(),
                  Image.DynInfo.NeededLibs.end(),
                  Bind->second.Module) == Image.DynInfo.NeededLibs.end())
      return std::nullopt;
    // objc4/runtime/objc-exception.mm exports void objc_terminate(void),
    // which invokes std::terminate. It consumes no exception register and
    // has no normal successor; callers still retain their EH metadata.
    // https://github.com/apple-oss-distributions/objc4/blob/main/runtime/objc-exception.mm
    Signature.ReturnType = NdType::makeVoid();
    Result.DoesNotReturn = true;
  } else if (Canonical == "objc_exception_throw") {
    const auto Bind = Image.DyldBindSlots.find(ImportSlot);
    if (Bind == Image.DyldBindSlots.end() ||
        Bind->second.Module != "/usr/lib/libobjc.A.dylib")
      return std::nullopt;
    Signature.ReturnType = NdType::makeVoid();
    Signature.Parameters = {{"exception", Object}};
    Result.DoesNotReturn = true;
  } else if (Canonical == "objc_getProperty") {
    const auto Bind = Image.DyldBindSlots.find(ImportSlot);
    if (Bind == Image.DyldBindSlots.end() ||
        Bind->second.Module != "/usr/lib/libobjc.A.dylib")
      return std::nullopt;
    // objc4/runtime/objc-accessors.mm: id, SEL, ptrdiff_t, BOOL. Preserve the
    // runtime operation: an atomic getter retains under the property lock and
    // autoreleases its result. Reading the ivar directly is not equivalent.
    Signature.ReturnType = Object;
    Signature.Parameters = {
        {"object", Object},
        {"selector", Object},
        {"offset", NdType::makeInt(8)},
        {"atomic", NdType::makeInt(1, Image.Arch == Arch::X64)}};
  } else if (Canonical == "objc_setProperty_atomic" ||
             Canonical == "objc_setProperty_nonatomic" ||
             Canonical == "objc_setProperty_atomic_copy" ||
             Canonical == "objc_setProperty_nonatomic_copy") {
    Signature.ReturnType = NdType::makeVoid();
    Signature.Parameters = {{"object", Object},
                            {"selector", Object},
                            {"value", Object},
                            {"offset", NdType::makeInt(8)}};
  } else {
    return std::nullopt;
  }
  std::string Diagnostic;
  if (!assignDarwinScalarSourceABI(Signature, Image.Arch, Diagnostic))
    return std::nullopt;
  if (ArgumentRegister)
    Signature.Parameters[0].Location.RegisterOffset =
        a64reg::X0 + *ArgumentRegister * 8;
  const auto Bind = Image.DyldBindSlots.find(ImportSlot);
  if (ReturnsArgument && Bind != Image.DyldBindSlots.end() &&
      Bind->second.Module == "/usr/lib/libobjc.A.dylib")
    Result.ReturnedArgument = 0;
  // These routines preserve the corresponding message's overrides. Use its
  // declared result type, never an allocation or pointer-identity assumption.
  if (Bind != Image.DyldBindSlots.end() &&
      Bind->second.Module == "/usr/lib/libobjc.A.dylib") {
    if (Canonical == "objc_alloc")
      Result.RuntimeObjCResultType = {0, {"alloc"}};
    else if (Canonical == "objc_allocWithZone")
      Result.RuntimeObjCResultType = {0, {"allocWithZone:"}};
    else if (Canonical == "objc_alloc_init")
      Result.RuntimeObjCResultType = {0, {"alloc", "init"}};
    else if (Canonical == "objc_opt_new")
      Result.RuntimeObjCResultType = {0, {"new"}};
  }
  return Result;
}

bool objcSelectorStubOverwritesCommand(const BinaryImage &Image, va_t Address) {
  if (Image.Format != BinaryFormat::MachO || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits64 || Image.Arch != Arch::AArch64)
    return false;
  const auto *Section = Image.getSectionFor(Address);
  if (!Section || Section->Name != section_names::macho::ObjCStubs)
    return false;
  const auto Target = veneer(Image, Address);
  return Target && Target->Name == "objc_msgSend" &&
         Target->SelectorSlot != 0 && !Target->Selector.empty();
}

bool objcSelectorStubPreservesNonvolatileRegisters(const BinaryImage &Image,
                                                   va_t Address) {
  if (!objcSelectorStubOverwritesCommand(Image, Address))
    return false;
  const auto Target = veneer(Image, Address);
  return Target && strongObjCMessageImport(Image, Target->ImportSlot);
}

bool isImmutableObjCMessageImport(const BinaryImage &Image, va_t Slot) {
  return Image.isMachO() && strongObjCMessageImport(Image, Slot) &&
         isImmutableImageImportSlot(Image, Slot);
}

bool objcSelectorStubMatches(const BinaryImage &Image, va_t Address,
                             va_t SelectorReferenceAddress,
                             llvm::StringRef Selector) {
  if (!SelectorReferenceAddress || Selector.empty() ||
      !objcSelectorStubOverwritesCommand(Image, Address))
    return false;
  const auto Target = veneer(Image, Address);
  return Target && Target->SelectorSlot == SelectorReferenceAddress &&
         Target->Selector == Selector;
}

std::optional<SourceCallTypeHint>
objcSelectorStubSourceCallHint(const BinaryImage &Image, va_t Address) {
  if (!objcSelectorStubPreservesNonvolatileRegisters(Image, Address))
    return std::nullopt;
  const auto Target = veneer(Image, Address);
  const auto Signature = objcSelectorSourceTypeHint(Image, Target->Selector);
  if (!Signature)
    return std::nullopt;
  SourceCallTypeHint Hint;
  Hint.CallKind = SourceCallTypeHint::Kind::ObjCMessage;
  Hint.TargetAddress = Address;
  Hint.SelectorReferenceAddress = Target->SelectorSlot;
  Hint.Selector = Target->Selector;
  Hint.Signature = *Signature;
  return Hint;
}

std::optional<SourceCallTypeHint>
objcImmutableSelectorStubSourceCallHint(const BinaryImage &Image,
                                        va_t Address) {
  const auto H = objcSelectorStubSourceCallHint(Image, Address);
  const auto V = H ? veneer(Image, Address) : std::nullopt;
  if (!H || !V ||
      H->Selector.size() >
          ::neverd::limits::loader::
              kObjCCallHintsObjcImmutableSelectorStubSourceCallHintHSelectorSizeLimit ||
      !readImmutableCodeBytes(Image, Address, 20))
    return std::nullopt;
  const auto *Code = Image.getSectionFor(Address);
  const auto *Import = Image.getSectionFor(V->ImportSlot);
  const auto *Reference = Image.getSectionFor(V->SelectorSlot);
  if (!Code || !Import || !Reference ||
      (Code->Type & llvm::MachO::SECTION_TYPE) != llvm::MachO::S_REGULAR ||
      (Import->Type & llvm::MachO::SECTION_TYPE) !=
          llvm::MachO::S_NON_LAZY_SYMBOL_POINTERS ||
      ((Reference->Type & llvm::MachO::SECTION_TYPE) !=
           llvm::MachO::S_REGULAR &&
       (Reference->Type & llvm::MachO::SECTION_TYPE) !=
           llvm::MachO::S_LITERAL_POINTERS) ||
      !isImmutableImageImportSlot(Image, V->ImportSlot))
    return std::nullopt;
  // libobjc may replace the selector reference during registration. Its
  // original name is structural evidence, never a frozen runtime SEL value.
  const auto Name = readInitialImageSelectorPointer(Image, V->SelectorSlot);
  const auto *Text = Name ? Image.getSectionFor(*Name) : nullptr;
  if (!Text ||
      ((Text->Type & llvm::MachO::SECTION_TYPE) != llvm::MachO::S_REGULAR &&
       (Text->Type & llvm::MachO::SECTION_TYPE) !=
           llvm::MachO::S_CSTRING_LITERALS))
    return std::nullopt;
  const auto Bytes =
      Name ? readImmutableImageBytes(Image, *Name, H->Selector.size() + 1)
           : std::nullopt;
  if (!Bytes || Bytes->back() ||
      !std::equal(H->Selector.begin(), H->Selector.end(), Bytes->begin()))
    return std::nullopt;
  return H;
}

std::optional<ObjCArgumentTailCall>
objcArgumentTailCall(const BinaryImage &Image, va_t Address) {
  if (Image.Format != BinaryFormat::MachO || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits64 || Image.Arch != Arch::AArch64 ||
      Address % 4 || Address > InvalidVA - 8 || !Image.isCodeAddress(Address))
    return std::nullopt;
  const auto *Bytes = Image.readVA(Address, 8);
  if (!Bytes)
    return std::nullopt;
  const auto Move = llvm::support::endian::read32le(Bytes);
  const auto Branch = llvm::support::endian::read32le(Bytes + 4);
  const unsigned Register = (Move >> 16) & 31;
  const unsigned Destination = Move & 31;
  if ((Move & 0xffe0ffe0u) != 0xaa0003e0u || Register < 19 || Register > 28 ||
      Destination > 7 || Destination == 1 ||
      (Branch & 0xfc000000u) != 0x14000000u ||
      !sourceLocalLeafRange(Image, Address, 8))
    return std::nullopt;
  const auto Target = branch::a64BranchTarget(Branch, Address + 4);
  if (!Target || !objcSelectorStubPreservesNonvolatileRegisters(Image, *Target))
    return std::nullopt;
  return ObjCArgumentTailCall{*Target, a64reg::X0 + Register * 8,
                              a64reg::X0 + Destination * 8};
}

std::optional<SourceCallTypeHint>
objcSelectorStubSentinelSourceCallHint(const BinaryImage &Image, va_t Address,
                                       const ObjCReceiverTypeHint &Receiver,
                                       llvm::ArrayRef<va_t> Objects) {
  const auto Target = veneer(Image, Address);
  if (!Target || Target->Name != "objc_msgSend" || !Target->SelectorSlot)
    return std::nullopt;
  if (!strongObjCMessageImport(Image, Target->ImportSlot))
    return std::nullopt;
  auto Hint =
      objcSentinelSourceCallHint(Image, Target->Selector, Receiver, Objects);
  if (Hint) {
    Hint->TargetAddress = Address;
    Hint->SelectorReferenceAddress = Target->SelectorSlot;
  }
  return Hint;
}

std::optional<SourceCallTypeHint>
objcSelectorStubDynamicFormatSourceCallHint(const BinaryImage &Image,
                                            va_t Address) {
  if (!objcSelectorStubOverwritesCommand(Image, Address))
    return std::nullopt;
  const auto Target = veneer(Image, Address);
  if (!Target || Target->Name != "objc_msgSend" || Target->Selector.empty() ||
      !Target->SelectorSlot)
    return std::nullopt;
  auto Hint =
      objcDynamicFormatWithoutArgumentsSourceCallHint(Image, Target->Selector);
  if (!Hint || !Hint->Format ||
      Hint->Format->FixedCount != Hint->Signature.Parameters.size())
    return std::nullopt;
  Hint->TargetAddress = Address;
  Hint->SelectorReferenceAddress = Target->SelectorSlot;
  return Hint;
}

static std::map<va_t, SourceCallTypeHint> sourceCallCandidates(
    const BinaryImage &Image, const LowFunc &Function,
    const std::map<unsigned, ObjCReceiverTypeHint> *BlockParameters,
    const std::map<uint64_t, ObjCReceiverTypeHint> *BlockCaptures) {
  std::map<va_t, SourceCallTypeHint> Result;
  if (Image.Format != BinaryFormat::MachO || Image.IsRelocatable ||
      Image.Bits != Bitness::Bits64 ||
      (Image.Arch != Arch::AArch64 && Image.Arch != Arch::X64))
    return Result;
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto RegisterCopies = sourceRegisterCopies(Image, Function);
  const auto ClassGetters = sourceClassGetterCalls(Image, Function);
  std::optional<SourceLocalCalls> LocalCalls;
  const size_t Count = Function.Blocks.size();
  if (Count >
      ::neverd::limits::loader::kObjCCallHintsSourceCallCandidatesCountLimit)
    return {};
  std::map<int, size_t> BlockIndices;
  for (size_t I = 0; I < Function.Blocks.size(); ++I)
    if (!BlockIndices.emplace(Function.Blocks[I].Id, I).second)
      return {};
  // Only reciprocal ordinary edges carry machine-state facts. Explicit
  // entry roles and exceptional entries contribute an unknown incoming state.
  // Unvisited predecessors are the dataflow bottom, not an unknown value;
  // later backedges can invalidate provisional facts before publication.
  std::vector<std::vector<size_t>> Parents(Count), Children(Count);
  std::vector<bool> Roots(Count), ExceptionalRoots(Count), Queued(Count);
  std::map<va_t, unsigned> CallOccurrences;
  for (size_t I = 0; I < Count; ++I) {
    const auto &Block = Function.Blocks[I];
    Roots[I] = Block.StartAddr == Function.Entry || Block.Preds.empty() ||
               Function.ModuleAnalysisRoots.count(Block.StartAddr) ||
               Function.OrdinaryModuleAnalysisRoots.count(Block.StartAddr) ||
               !Block.ExceptionalPreds.empty();
    ExceptionalRoots[I] = !Block.ExceptionalPreds.empty();
    for (int Parent : Block.Preds) {
      const auto Found = BlockIndices.find(Parent);
      if (Found == BlockIndices.end() ||
          !Function.Blocks[Found->second].hasSucc(Block.Id))
        return {};
      Parents[I].push_back(Found->second);
    }
    for (int Child : Block.Succs) {
      const auto Found = BlockIndices.find(Child);
      if (Found == BlockIndices.end() ||
          !llvm::is_contained(Function.Blocks[Found->second].Preds, Block.Id))
        return {};
      Children[I].push_back(Found->second);
    }
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        ++CallOccurrences[Op.Addr];
  }
  for (const auto &Block : Function.Blocks)
    for (const auto &Edge : Block.ExceptionalSuccs) {
      if (Edge.BlockId < 0)
        continue; // An unwind outside this function has no local successor.
      const auto Found = BlockIndices.find(Edge.BlockId);
      if (Found == BlockIndices.end())
        return {};
      Roots[Found->second] = true;
      ExceptionalRoots[Found->second] = true;
    }
  using Facts = CallFacts;
  using Hints = std::map<va_t, SourceCallTypeHint>;
  Facts EntryFacts;
  if (llvm::count_if(Function.Blocks, [&](const auto &Block) {
        return Block.StartAddr == Function.Entry;
      }) == 1) {
    const auto Stack = NdVar::reg(TRI.StackPointer, 8);
    EntryFacts.Values.emplace(key(Stack), Value{Value::Kind::Frame, 0, {}});
    EntryFacts.writeFrameBytes(Stack, true);
    if (const auto Receiver = objcMethodReceiverTypeHint(Image, Function.Entry))
      EntryFacts.Values.emplace(key(NdVar::reg(TRI.IntParamRegs[0], 8)),
                                Value{Value::Kind::Receiver, 0, {}, *Receiver});
    // The native entry is not an Objective-C wrapper. Its complete current
    // declaration supplies swiftself; canonical lifting authenticates all
    // bytes and CFG edges before the shared receiver facts can use that root.
    if (const auto Receiver =
            objcNativeSwiftSelfTypeHint(Image, Function.Entry)) {
      size_t Budget =
          ::neverd::limits::loader::kObjCCallHintsSourceCallCandidatesBudget;
      const auto Signature =
          swiftMangledReceiverClassMethodSourceABI(Image, Function.Entry);
      if (Signature &&
          Receiver->SourceParameter < Signature->Parameters.size() &&
          immutableNativeFrameMachineMatches(Image, Function, Budget))
        EntryFacts.Values.emplace(
            key(NdVar::reg(Signature->Parameters[Receiver->SourceParameter]
                               .Location.RegisterOffset,
                           8)),
            Value{Value::Kind::Receiver, 0, {}, *Receiver});
    }
    if (const auto Signature = objcMethodSourceTypeHint(Image, Function.Entry))
      for (size_t Index = 0; Index < Signature->Parameters.size(); ++Index) {
        const auto &Parameter = Signature->Parameters[Index];
        const auto &Type = Parameter.Type;
        const auto &Location = Parameter.Location;
        const bool CompleteForwardedScalar =
            Type && Type->Size == 8 &&
            (Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr);
        if ((!isObjCSelectorArgumentEvidenceType(Type, true) &&
             !CompleteForwardedScalar) ||
            Location.ValueBytes != 8)
          continue;
        Value V;
        V.TheKind = Value::Kind::SourceParameter;
        V.SourceMethodEntry = Function.Entry;
        V.SourceLocation = Location;
        V.Object = objcMethodParameterReceiverTypeHint(Image, Function.Entry,
                                                       unsigned(Index));
        if (Location.Kind == SourceABICarrierKind::IntegerRegister)
          EntryFacts.Values.emplace(key(NdVar::reg(Location.RegisterOffset, 8)),
                                    std::move(V));
        else if (Image.Arch == Arch::AArch64 && V.Object &&
                 Location.Kind == SourceABICarrierKind::Stack &&
                 Location.EntryStackOffset >= 0 &&
                 Location.EntryStackOffset <=
                     ::neverd::limits::ir::kMaxSourceStackArgumentBytes - 8 &&
                 Location.EntryStackOffset % 8 == 0)
          EntryFacts.FrameSlots.emplace(
              std::pair{Location.EntryStackOffset, 8U}, std::move(V));
      }
    if (BlockParameters)
      for (const auto &[Parameter, Root] : *BlockParameters) {
        if (Root.Origin != ObjCReceiverTypeHint::OriginKind::BlockParameter ||
            Root.Address != Function.Entry ||
            Root.SourceParameter != Parameter || Parameter >= 8 ||
            !Root.Steps.empty() || !objcReceiverTypeHintValid(Image, Root))
          continue;
        EntryFacts.Values.emplace(
            key(NdVar::reg(TRI.IntParamRegs[Parameter], 8)),
            Value{Value::Kind::Receiver, 0, {}, Root});
      }
    if (BlockCaptures && !BlockCaptures->empty() &&
        !objcMethodReceiverTypeHint(Image, Function.Entry)) {
      const bool Valid = std::all_of(
          BlockCaptures->begin(), BlockCaptures->end(),
          [&](const auto &Capture) {
            const auto &[Offset, Root] = Capture;
            return Offset >= 32 && Offset <= (1u << 20) - 8 &&
                   Offset % 8 == 0 &&
                   (Root.Origin ==
                        ObjCReceiverTypeHint::OriginKind::MethodEntry ||
                    Root.Origin ==
                        ObjCReceiverTypeHint::OriginKind::MethodParameter) &&
                   Root.Address != Function.Entry && Root.Steps.empty() &&
                   objcReceiverTypeHintValid(Image, Root);
          });
      if (Valid)
        EntryFacts.Values.emplace(key(NdVar::reg(TRI.IntParamRegs[0], 8)),
                                  Value{Value::Kind::BlockContext});
    }
  }
  // Enumerate preserved physical bytes through the authoritative ABI policy.
  // This retains upper bytes of partial integer aliases and only the preserved
  // prefix of a vector register. A balanced declared call also preserves SP.
  std::set<uint64_t> PreservedBytes;
  auto AddPreserved = [&](uint64_t Register) {
    const auto Size =
        TRI.callPreservedPrefixSize(Register, TRI.maxRegisterWidth(Register));
    for (unsigned I = 0; I < Size; ++I)
      PreservedBytes.insert(Register + I);
  };
  for (auto Register : TRI.CalleeSaveRegs)
    AddPreserved(Register);
  for (unsigned I = 0; I < TRI.VecRegCount; ++I)
    AddPreserved(TRI.VecRegBase + I * TRI.VecRegStride);
  for (unsigned I = 0; I < 8; ++I)
    PreservedBytes.insert(TRI.StackPointer + I);
  using ReceiverKey =
      std::tuple<ObjCReceiverTypeHint::OriginKind, va_t, std::string, bool,
                 std::vector<ObjCReceiverTypeHint::TypeStep>,
                 std::vector<ObjCReceiverTypeHint::OutParameterRoot>,
                 std::vector<ObjCReceiverTypeHint>, unsigned, va_t, uint32_t,
                 uint64_t, std::string>;
  std::map<ReceiverKey, ObjCReceiverDeclaration> ReceiverDeclarations;
  using TransferResult = std::optional<Facts>;
  auto Transfer = [&](size_t Index, Facts State,
                      Hints &BlockHints) -> TransferResult {
    auto &Values = State.Values;
    const auto &Block = Function.Blocks[Index];
    va_t PreviousAddress = InvalidVA;
    auto Read = [&](const NdVar &V) -> std::optional<Value> {
      if (V.Space == VnodeSpace::CONST)
        return Value{Value::Kind::Number, V.Offset, {}};
      auto It = Values.find(key(V));
      return It == Values.end() ? std::nullopt
                                : std::optional<Value>(It->second);
    };
    auto CopiedBlockInput = [&](const NdVar &V) {
      for (const auto &[K, Fact] : Values)
        if (Fact.Block && std::get<0>(K) == V.Space &&
            std::get<1>(K) < V.Offset + V.Size &&
            V.Offset < std::get<1>(K) + std::get<2>(K))
          return true;
      return false;
    };
    auto StackBlock = [&](const Value &Address,
                          va_t CopySite) -> std::optional<Value> {
      if (Address.TheKind != Value::Kind::Frame || State.FrameEscaped)
        return std::nullopt;
      const int64_t Base = static_cast<int64_t>(Address.Number);
      auto Word = [&](int64_t Offset, unsigned Size) -> std::optional<Value> {
        const auto It = State.FrameSlots.find({Base + Offset, Size});
        return It == State.FrameSlots.end() ? std::nullopt
                                            : std::optional<Value>(It->second);
      };
      auto Bits = [&](const std::optional<Value> &V,
                      unsigned Size) -> std::optional<uint64_t> {
        if (!V)
          return std::nullopt;
        if (V->TheKind == Value::Kind::Number)
          return V->Number;
        if (V->TheKind != Value::Kind::ImageBytes)
          return std::nullopt;
        auto Bytes = readImmutableImageBytes(Image, V->Number, Size);
        if (!Bytes)
          return std::nullopt;
        uint64_t Result = 0;
        for (unsigned I = 0; I < Size; ++I)
          Result |= uint64_t((*Bytes)[I]) << (8 * I);
        return Result;
      };
      const auto Isa = Word(0, 8), Invoke = Word(16, 8), D = Word(24, 8);
      auto Flags = Bits(Word(8, 8), 8);
      if (!Flags) {
        const auto Low = Bits(Word(8, 4), 4), High = Bits(Word(12, 4), 4);
        if (Low && High)
          Flags = (*Low & UINT32_MAX) | (*High << 32);
      }
      if (!Isa || Isa->TheKind != Value::Kind::BlockIsa || !Invoke ||
          Invoke->TheKind != Value::Kind::Number ||
          !Image.isCodeAddress(Invoke->Number) || !D ||
          D->TheKind != Value::Kind::Number || !Flags || *Flags > UINT32_MAX ||
          ((*Flags & (1u << 28)) && !(*Flags & (1u << 23))))
        return std::nullopt;
      std::string Error;
      const auto Descriptor =
          readObjCBlockDescriptor(Image, D->Number, uint32_t(*Flags), Error);
      if (!Descriptor || !Descriptor->InvokeTypeHint ||
          !Descriptor->Limitations.empty())
        return std::nullopt;
      Value V{Value::Kind::CopiedBlock};
      V.Block =
          BlockIdentity{CopySite, D->Number, Invoke->Number, uint32_t(*Flags)};
      return V;
    };
    auto Clobber = [&](const SourceFunctionTypeHint *Signature,
                       bool PreserveReceiverRegisters = false) {
      State.FreshNilFrameSlots.clear();
      const bool KnownABI = Signature && Signature->HasExplicitABI;
      if (!KnownABI) {
        for (auto It = State.TypedFrameSlots.begin();
             It != State.TypedFrameSlots.end();)
          if (It->second.TheKind == Value::Kind::Selector)
            It = State.TypedFrameSlots.erase(It);
          else
            ++It;
        State.FastEnumItems.clear();
        for (const auto &[K, V] : Values) {
          const auto &[Space, Offset, Size] = K;
          if (Space != VnodeSpace::REG ||
              (Offset == TRI.StackPointer && Size == 8) ||
              V.TheKind != Value::Kind::Frame)
            continue;
          State.DeclaredObjectFrameSlots.clear();
          State.escapeTypedFrameFrom(V);
        }
        for (const auto &[Space, Byte] : State.FrameBytes) {
          if (Space != VnodeSpace::REG ||
              (TRI.StackPointer <= Byte && Byte < TRI.StackPointer + 8))
            continue;
          const bool Exact = llvm::any_of(Values, [&](const auto &Entry) {
            const auto &[K, V] = Entry;
            const auto &[ValueSpace, Offset, Size] = K;
            return ValueSpace == Space && V.TheKind == Value::Kind::Frame &&
                   Offset <= Byte && Byte < Offset + Size;
          });
          if (!Exact) {
            State.escapeTypedFrame();
            break;
          }
        }
        State.escapeFrame();
      } else {
        int64_t ArgumentBytes = 0;
        const int64_t ReturnAddressBytes = Image.Arch == Arch::X64 ? 8 : 0;
        auto CheckArgument = [&](const SourceABIValueLocation &Location) {
          if (Location.Kind == SourceABICarrierKind::IntegerRegister ||
              Location.Kind == SourceABICarrierKind::FloatingRegister ||
              Location.Kind == SourceABICarrierKind::IndirectResultPointer) {
            const auto Argument =
                NdVar::reg(Location.RegisterOffset, Location.ValueBytes);
            if (State.mayBeFrame(Argument)) {
              const auto Address = Read(Argument);
              if (!Address || Address->TheKind != Value::Kind::Frame)
                State.FastEnumItems.clear();
              else {
                const auto Base = static_cast<int64_t>(Address->Number);
                for (auto It = State.FastEnumItems.begin();
                     It != State.FastEnumItems.end();)
                  if (It->first.first >= Base && It->first.first - Base <= 32)
                    It = State.FastEnumItems.erase(It);
                  else
                    ++It;
              }
              State.escapeTypedFrameFrom(Address);
              State.escapeFrame();
            }
            if (CopiedBlockInput(
                    NdVar::reg(Location.RegisterOffset, Location.ValueBytes)))
              State.forgetCopiedBlocks();
          } else if (Location.Kind == SourceABICarrierKind::Stack) {
            const int64_t Begin =
                Location.EntryStackOffset - ReturnAddressBytes;
            if (Begin < 0 ||
                Begin > ::neverd::limits::ir::kMaxSourceStackArgumentBytes ||
                Location.ValueBytes >
                    ::neverd::limits::ir::kMaxSourceStackArgumentBytes - Begin)
              State.escapeTypedFrame();
            if (Begin < 0 ||
                Begin > ::neverd::limits::ir::kMaxSourceStackArgumentBytes ||
                Location.ValueBytes >
                    ::neverd::limits::ir::kMaxSourceStackArgumentBytes - Begin)
              State.escapeFrame();
            else
              ArgumentBytes =
                  std::max(ArgumentBytes, Begin + Location.ValueBytes);
          }
        };
        for (const auto &Parameter : Signature->Parameters) {
          CheckArgument(Parameter.Location);
          for (const auto &Component : Parameter.Components)
            CheckArgument(Component);
        }
        if (Signature->ReturnLocation.Kind ==
            SourceABICarrierKind::IndirectResultPointer)
          CheckArgument(Signature->ReturnLocation);
        const auto Stack = Read(NdVar::reg(TRI.StackPointer, 8));
        if (!Stack || Stack->TheKind != Value::Kind::Frame) {
          State.FrameSlots.clear();
          State.TypedFrameSlots.clear();
        } else {
          // Exclude outgoing argument storage and its alignment padding. The
          // callee may also overwrite everything below the current call SP.
          const auto Begin = static_cast<int64_t>(Stack->Number) +
                             ((ArgumentBytes + 15) & -int64_t(16));
          for (auto It = State.FrameSlots.begin();
               It != State.FrameSlots.end();)
            if (It->first.first < Begin)
              It = State.FrameSlots.erase(It);
            else
              ++It;
          for (auto It = State.TypedFrameSlots.begin();
               It != State.TypedFrameSlots.end();)
            if (It->first.first < Begin)
              It = State.TypedFrameSlots.erase(It);
            else
              ++It;
        }
      }
      for (auto It = Values.begin(); It != Values.end();) {
        const auto &[Space, Offset, Size] = It->first;
        // Exact libobjc dispatch and an authenticated local BL both obey
        // Darwin's callee-saved register contract even when the call's source
        // signature is unavailable. Frame-pointer identity follows that same
        // physical preservation contract. Unknown arguments still escape the
        // frame before this step; keeping the pointer does not restore any
        // escaped storage or establish a call signature.
        const bool PreservedIdentity =
            PreserveReceiverRegisters &&
            (It->second.TheKind == Value::Kind::Receiver ||
             It->second.TheKind == Value::Kind::Frame ||
             (It->second.TheKind == Value::Kind::SourceParameter &&
              It->second.Object.has_value())) &&
            Space == VnodeSpace::REG && TRI.isCallPreserved(Offset, Size);
        const bool StackIdentity = Space == VnodeSpace::REG &&
                                   Offset == TRI.StackPointer && Size == 8 &&
                                   It->second.TheKind == Value::Kind::Frame;
        if ((!KnownABI && !PreservedIdentity && !StackIdentity) ||
            (KnownABI && (Space != VnodeSpace::REG ||
                          (!(Offset == TRI.StackPointer && Size == 8) &&
                           !TRI.isCallPreserved(Offset, Size)))))
          It = Values.erase(It);
        else
          ++It;
      }
      for (auto It = State.FrameBytes.begin(); It != State.FrameBytes.end();)
        if (It->first != VnodeSpace::REG ||
            ((!KnownABI &&
              !(TRI.StackPointer <= It->second &&
                It->second < TRI.StackPointer + 8) &&
              !(PreserveReceiverRegisters &&
                PreservedBytes.count(It->second))) ||
             (KnownABI && !PreservedBytes.count(It->second))))
          It = State.FrameBytes.erase(It);
        else
          ++It;
    };
    for (size_t OpIndex = 0; OpIndex < Block.Ops.size(); ++OpIndex) {
      const auto &Op = Block.Ops[OpIndex];
      if (Op.Addr != PreviousAddress) {
        for (auto It = Values.begin(); It != Values.end();)
          if (std::get<0>(It->first) == VnodeSpace::TEMP)
            It = Values.erase(It);
          else
            ++It;
        for (auto It = State.FrameBytes.begin(); It != State.FrameBytes.end();)
          if (It->first == VnodeSpace::TEMP)
            It = State.FrameBytes.erase(It);
          else
            ++It;
        PreviousAddress = Op.Addr;
      }
      const bool OriginalLoad =
          Image.Arch == Arch::AArch64 && lowAArch64AddressLoadShapeIsValid(Op);
      if (Op.Opcode == NdOp::INTRINSIC && !OriginalLoad) {
        Clobber(nullptr);
        continue;
      }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        if (CallOccurrences.at(Op.Addr) != 1) {
          Clobber(nullptr);
          continue;
        }
        if (const auto Site = sourceCallOccurrenceKey(Op); Site) {
          if (const auto Found = ClassGetters.find(*Site);
              Found != ClassGetters.end()) {
            // Only transfer machine input/frame facts. The ordinary CALL
            // still requires independent native declaration and closure.
            SourceFunctionTypeHint Signature;
            Signature.ReturnType = NdType::makeInt(8, false);
            std::string Error;
            if (!assignDarwinScalarSourceABI(Signature, Image.Arch, Error))
              return std::nullopt;
            Clobber(&Signature);
            Values[key(NdVar::reg(TRI.IntReturnRegs.front(), 8))] =
                Value{Value::Kind::Receiver,
                      0,
                      {},
                      ObjCReceiverTypeHint{
                          ObjCReceiverTypeHint::OriginKind::ClassReference,
                          Found->second.Slot, Found->second.ClassName, true}};
            continue;
          }
          const auto Found = RegisterCopies.find(*Site);
          if (Found != RegisterCopies.end()) {
            struct Snapshot {
              uint64_t Destination;
              std::optional<Value> Fact;
              std::array<bool, 8> Frame;
            };
            std::vector<Snapshot> Snapshots;
            for (const auto &[Destination, Source] : Found->second.Registers) {
              Snapshot Copy{Destination, std::nullopt, {}};
              if (const auto *Entry =
                      std::get_if<SourceEntryRegister>(&Source)) {
                Copy.Fact = Read(NdVar::reg(Entry->Offset, 8));
                for (unsigned I = 0; I < 8; ++I)
                  Copy.Frame[I] = State.FrameBytes.count(
                      {VnodeSpace::REG, Entry->Offset + I});
              } else {
                Copy.Fact =
                    Value{Value::Kind::Number,
                          std::get<SourceConstantStringAddress>(Source).Address,
                          {}};
              }
              Snapshots.push_back(std::move(Copy));
            }
            if (const auto &Store = Found->second.StackStore) {
              const auto Stack = Read(NdVar::reg(TRI.StackPointer, 8));
              if (!Stack || Stack->TheKind != Value::Kind::Frame)
                return std::nullopt;
              const auto Offset = static_cast<int64_t>(Stack->Number);
              if (!sourceStackStoreFitsFrame(Offset) || State.FrameEscaped ||
                  !State.typedFrameRangePrivate(Offset, 8))
                return std::nullopt;
              std::optional<Value> Stored;
              if (const auto *Entry =
                      std::get_if<SourceEntryRegister>(&Store->Value)) {
                const auto Input = NdVar::reg(Entry->Offset, 8);
                if (State.mayBeFrame(Input) || CopiedBlockInput(Input))
                  return std::nullopt;
                Stored = Read(Input);
                if (Stored && Stored->Block)
                  return std::nullopt;
                if (Stored && Stored->TheKind != Value::Kind::Number &&
                    Stored->TheKind != Value::Kind::Receiver &&
                    Stored->TheKind != Value::Kind::SourceParameter)
                  Stored.reset();
              } else {
                Stored = Value{
                    Value::Kind::Number,
                    std::get<SourceConstantStringAddress>(Store->Value).Address,
                    {}};
              }
              State.invalidateFrameRange(Offset, 8);
              State.invalidateTypedFrameRange(Offset, 8);
              if (Stored) {
                State.FrameSlots[{Offset, 8}] = *Stored;
                if (Stored->TheKind == Value::Kind::Receiver ||
                    Stored->TheKind == Value::Kind::SourceParameter)
                  State.TypedFrameSlots[{Offset, 8}] = *Stored;
              }
              if (State.FrameSlots.size() >
                      ::neverd::limits::loader::
                          kObjCCallHintsSourceCallCandidatesTransferStateFrameSlotsSizeLimit ||
                  State.TypedFrameSlots.size() >
                      ::neverd::limits::loader::
                          kObjCCallHintsSourceCallCandidatesTransferStateTypedFrameSlotsSizeLimit)
                return std::nullopt;
            }
            for (auto &Copy : Snapshots) {
              for (auto It = Values.begin(); It != Values.end();)
                if (std::get<0>(It->first) == VnodeSpace::REG &&
                    std::get<1>(It->first) < Copy.Destination + 8 &&
                    Copy.Destination <
                        std::get<1>(It->first) + std::get<2>(It->first))
                  It = Values.erase(It);
                else
                  ++It;
              if (Copy.Fact)
                Values.emplace(key(NdVar::reg(Copy.Destination, 8)),
                               std::move(*Copy.Fact));
              for (unsigned I = 0; I < 8; ++I) {
                const auto Byte =
                    std::pair{VnodeSpace::REG, Copy.Destination + I};
                State.FrameBytes.erase(Byte);
                if (Copy.Frame[I])
                  State.FrameBytes.insert(Byte);
              }
            }
            if (State.FrameBytes.size() >
                ::neverd::limits::loader::
                    kObjCCallHintsSourceCallCandidatesTransferStateFrameBytesSizeLimit)
              return std::nullopt;
            continue;
          }
        }
        std::optional<Dispatch> Target;
        auto V = Op.NumInputs ? Read(Op.Inputs[0]) : std::nullopt;
        if (Op.Opcode == NdOp::INDIR_CALL && V && V->Block &&
            V->TheKind == Value::Kind::BlockInvoke) {
          const auto Receiver = Read(NdVar::reg(TRI.IntParamRegs[0], 8));
          std::string Error;
          const auto D = readObjCBlockDescriptor(Image, V->Block->Descriptor,
                                                 V->Block->Flags, Error);
          if (Receiver && Receiver->TheKind == Value::Kind::CopiedBlock &&
              Receiver->Number == 0 && Receiver->Block == V->Block && D &&
              D->InvokeTypeHint && D->Limitations.empty()) {
            SourceCallTypeHint Hint;
            Hint.CallKind = SourceCallTypeHint::Kind::BlockInvoke;
            Hint.Signature = *D->InvokeTypeHint;
            Clobber(&Hint.Signature);
            BlockHints.emplace(Op.Addr, std::move(Hint));
            continue;
          }
        }
        if (V && V->TheKind == Value::Kind::Import)
          Target = Dispatch{V->Name, {}, 0, V->Number};
        else if (V && V->TheKind == Value::Kind::Number) {
          if (Op.Opcode == NdOp::INDIR_CALL &&
              Op.Inputs[0].Space == VnodeSpace::CONST) {
            auto Name = importAt(Image, V->Number);
            if (!Name.empty())
              Target = Dispatch{Name, {}, 0, V->Number};
          } else if (Op.Opcode == NdOp::CALL) {
            Target = veneer(Image, V->Number);
            if (!Target)
              if (const auto Tail = objcArgumentTailCall(Image, V->Number)) {
                Target = veneer(Image, Tail->SelectorStub);
                if (Target)
                  Target->ArgumentCopy = *Tail;
              }
            if (!Target)
              if (const auto Runtime =
                      objcReleaseTailSourceCallHint(Image, V->Number))
                Target = Dispatch{Runtime->TargetName, {}, 0, V->Number};
          }
        }
        if (V && V->TheKind == Value::Kind::Number && Op.Opcode == NdOp::CALL) {
          auto CompilerRT = darwinCompilerRTSourceCallHint(Image, V->Number);
          if (CompilerRT) {
            Clobber(&CompilerRT->Signature);
            BlockHints.emplace(Op.Addr, std::move(*CompilerRT));
            continue;
          }
        }
        if (Target) {
          auto Runtime = objcRuntimeSourceCallHint(Image, Target->ImportSlot);
          if (!Runtime)
            Runtime = swiftRuntimeSourceCallHint(Image, Target->ImportSlot);
          if (!Runtime)
            Runtime = darwinRuntimeSourceCallHint(Image, Target->ImportSlot);
          if (!Runtime)
            Runtime = swiftStringSourceCallHint(Image, Target->ImportSlot);
          if (!Runtime) {
            const auto Declaration =
                darwinRuntimeFormatDeclaration(Image, Target->ImportSlot);
            if (Declaration) {
              const auto &Location =
                  Declaration->Signature
                      .Parameters[Declaration->FormatParameter]
                      .Location;
              const auto Format =
                  Location.Kind == SourceABICarrierKind::IntegerRegister
                      ? Read(NdVar::reg(Location.RegisterOffset, 8))
                      : std::nullopt;
              if (Format && Format->TheKind == Value::Kind::Number)
                Runtime = darwinFormattedSourceCallHint(
                    Image, Target->ImportSlot, Format->Number);
            }
          }
          if (Runtime) {
            std::optional<Value> ReturnedReceiver;
            const auto &Signature = Runtime->Signature;
            const auto &Return = Signature.ReturnLocation;
            const auto Bind = Image.DyldBindSlots.find(Runtime->TargetAddress);
            if (Runtime->CallKind ==
                    SourceCallTypeHint::Kind::ObjCRuntimeCall &&
                Runtime->TargetName == "objc_retain" &&
                Signature.Parameters.size() == 1 &&
                Signature.Parameters[0].Location.Kind ==
                    SourceABICarrierKind::IntegerRegister &&
                Signature.Parameters[0].Location.ValueBytes == 8) {
              const auto Input = Read(NdVar::reg(
                  Signature.Parameters[0].Location.RegisterOffset, 8));
              if (Input && Input->TheKind == Value::Kind::SourceParameter) {
                const auto SameSourceLocation = [&](const auto &Location) {
                  return std::tie(Location.Kind, Location.RegisterOffset,
                                  Location.EntryStackOffset,
                                  Location.ValueBytes,
                                  Location.ExtendTo32Bits) ==
                         std::tie(Input->SourceLocation.Kind,
                                  Input->SourceLocation.RegisterOffset,
                                  Input->SourceLocation.EntryStackOffset,
                                  Input->SourceLocation.ValueBytes,
                                  Input->SourceLocation.ExtendTo32Bits);
                };
                auto Mark = [&](auto &Facts) {
                  for (auto &[K, Fact] : Facts)
                    if (Fact.TheKind == Value::Kind::SourceParameter &&
                        Fact.SourceMethodEntry == Input->SourceMethodEntry &&
                        SameSourceLocation(Fact.SourceLocation))
                      Fact.SourceConsumedAsObject = true;
                };
                Mark(Values);
                Mark(State.FrameSlots);
                Mark(State.TypedFrameSlots);
              }
            }
            const bool CopiesStackBlock =
                Bind != Image.DyldBindSlots.end() &&
                ((Runtime->CallKind ==
                      SourceCallTypeHint::Kind::ObjCRuntimeCall &&
                  Runtime->TargetName == "objc_retainBlock" &&
                  Bind->second.Module == "/usr/lib/libobjc.A.dylib") ||
                 (Runtime->CallKind ==
                      SourceCallTypeHint::Kind::DarwinRuntimeCall &&
                  Runtime->TargetName == "_Block_copy" &&
                  darwinExportModuleMatches("/usr/lib/libSystem.B.dylib|/usr/"
                                            "lib/system/libsystem_blocks.dylib",
                                            Bind->second.Module)));
            if (CopiesStackBlock && Signature.Parameters.size() == 1 &&
                Signature.Parameters[0].Location.Kind ==
                    SourceABICarrierKind::IntegerRegister &&
                Signature.Parameters[0].Location.ValueBytes == 8 &&
                Return.Kind == SourceABICarrierKind::IntegerRegister &&
                Return.ValueBytes == 8) {
              const auto Input = Read(NdVar::reg(
                  Signature.Parameters[0].Location.RegisterOffset, 8));
              if (Input)
                ReturnedReceiver = StackBlock(*Input, Op.Addr);
            }
            if (Runtime->ReturnedArgument &&
                *Runtime->ReturnedArgument < Signature.Parameters.size()) {
              const auto &Argument =
                  Signature.Parameters[*Runtime->ReturnedArgument].Location;
              if (Argument.Kind == SourceABICarrierKind::IntegerRegister &&
                  Argument.ValueBytes == 8 &&
                  Return.Kind == SourceABICarrierKind::IntegerRegister &&
                  Return.ValueBytes == 8) {
                auto Input = Read(NdVar::reg(Argument.RegisterOffset, 8));
                if (Input && receiver(*Input))
                  ReturnedReceiver = std::move(Input);
              }
            }
            if (Runtime->RuntimeObjCResultType) {
              const auto &Effect = *Runtime->RuntimeObjCResultType;
              if (Effect.ReceiverArgument < Signature.Parameters.size() &&
                  Return.Kind == SourceABICarrierKind::IntegerRegister &&
                  Return.ValueBytes == 8) {
                const auto &Argument =
                    Signature.Parameters[Effect.ReceiverArgument].Location;
                const auto Input =
                    Argument.Kind == SourceABICarrierKind::IntegerRegister &&
                            Argument.ValueBytes == 8
                        ? Read(NdVar::reg(Argument.RegisterOffset, 8))
                        : std::nullopt;
                auto Type = Input ? receiver(*Input) : std::nullopt;
                for (const auto &Selector : Effect.Selectors)
                  if (Type)
                    Type =
                        objcReceiverCallResultTypeHint(Image, *Type, Selector);
                if (Type)
                  ReturnedReceiver =
                      Value{Value::Kind::Receiver, 0, {}, std::move(Type)};
              }
            }
            Clobber(&Signature);
            if (ReturnedReceiver)
              Values.emplace(key(NdVar::reg(Return.RegisterOffset, 8)),
                             std::move(*ReturnedReceiver));
            BlockHints.emplace(Op.Addr, std::move(*Runtime));
            continue;
          }
        }
        // A known import whose format contract is unresolved is still that
        // C routine. Selector-shaped register contents cannot turn it into
        // Objective-C message dispatch.
        if (Target && Target->Name != "objc_msgSend" &&
            Target->Name != "objc_msgSendSuper2") {
          Clobber(nullptr);
          continue;
        }
        if (Target && Target->Selector.empty()) {
          NdVar Selector;
          Selector.Space = VnodeSpace::REG;
          Selector.Offset = TRI.IntParamRegs[1];
          Selector.Size = 8;
          auto Name = Read(Selector);
          if (Name && Name->TheKind == Value::Kind::Selector)
            Target->Selector = Name->Name;
        }
        std::optional<ObjCReceiverTypeHint> SuperInitReceiver;
        const auto ArgumentRegister = [&](uint64_t Register) {
          return Target && Target->ArgumentCopy &&
                         Target->ArgumentCopy->DestinationRegister == Register
                     ? Target->ArgumentCopy->SourceRegister
                     : Register;
        };
        if (Target && !Target->Selector.empty()) {
          std::optional<ObjCReceiverTypeHint> Receiver;
          ObjCReceiverDeclaration Declaration;
          const auto Self =
              Read(NdVar::reg(ArgumentRegister(TRI.IntParamRegs[0]), 8));
          if (Self && Target->Name == "objc_msgSend")
            Receiver = receiver(*Self);
          if (Self && Target->Name == "objc_msgSendSuper2" &&
              Self->TheKind == Value::Kind::Frame) {
            const int64_t Base = static_cast<int64_t>(Self->Number);
            auto StoredReceiver = [&](int64_t Offset) -> std::optional<Value> {
              const auto Slot = std::pair{Offset, 8U};
              const auto Exact = State.FrameSlots.find(Slot);
              if (Exact != State.FrameSlots.end())
                return Exact->second;
              const auto Typed = State.TypedFrameSlots.find(Slot);
              return Typed != State.TypedFrameSlots.end() &&
                             State.typedFrameRangePrivate(Offset, 8)
                         ? std::optional<Value>(Typed->second)
                         : std::nullopt;
            };
            const auto DynamicValue = StoredReceiver(Base);
            const auto ClassValue = StoredReceiver(Base + 8);
            const auto Dynamic =
                DynamicValue ? receiver(*DynamicValue) : std::nullopt;
            const auto CurrentClass =
                ClassValue ? receiver(*ClassValue) : std::nullopt;
            if (Dynamic && isObjCInitFamily(Target->Selector))
              SuperInitReceiver = Dynamic;
            // objc_msgSendSuper2 selects the declaration from current_class;
            // the receiver word affects object identity, not the call ABI.
            // It may be an untyped result even when the exact class slot is
            // independently proven.
            if (CurrentClass && CurrentClass->IsClassMethod &&
                CurrentClass->Steps.empty()) {
              Receiver = CurrentClass;
              Declaration = objcSuperSourceTypeHint(Image, Target->Selector,
                                                    *CurrentClass);
            }
          }
          if (Receiver && Target->Name == "objc_msgSend") {
            auto [It, Inserted] = ReceiverDeclarations.try_emplace(std::tuple{
                Receiver->Origin, Receiver->Address, Receiver->ClassName,
                Receiver->IsClassMethod, Receiver->Steps,
                Receiver->OutParameters, Receiver->Alternatives,
                Receiver->SourceParameter, Receiver->BlockDescriptorAddress,
                Receiver->BlockDescriptorFlags, Receiver->BlockCaptureOffset,
                Target->Selector});
            if (Inserted)
              It->second = objcReceiverSourceTypeHint(Image, Target->Selector,
                                                      *Receiver);
            Declaration = It->second;
          }
          const bool Qualified = Declaration.HasDeclaration &&
                                 !Declaration.RequiresGlobalAgreement;
          auto Signature =
              Qualified ? Declaration.Signature
                        : objcSelectorSourceTypeHint(Image, Target->Selector);
          std::optional<SourceABIValueLocation> SelectorResultUse;
          std::optional<NdTypeKind> SelectorResultTypeUse;
          std::optional<SourceCallTypeHint::SelectorArgumentTypeEvidence>
              SelectorArgumentTypeUse;
          std::optional<SourceCallTypeHint::SelectorForwardingEvidence>
              SelectorForwardingUse;
          bool SelectorForwardingContract = false;
          std::optional<SourceCallTypeHint::SelectorArgumentStorageEvidence>
              SelectorArgumentStorageUse;
          std::optional<SourceCallTypeHint::ObjCIndirectResultStorageEvidence>
              ObjCIndirectResultStorage;
          if (!Signature && Qualified && Receiver &&
              Target->Name == "objc_msgSend" &&
              Receiver->Origin ==
                  ObjCReceiverTypeHint::OriginKind::MethodEntry &&
              Receiver->Address == Function.Entry && Receiver->Steps.empty()) {
            const auto NonNull = objcNonNilSelfSourceTypeHint(
                Image, Target->Selector, *Receiver);
            if (NonNull.HasDeclaration && !NonNull.RequiresGlobalAgreement &&
                NonNull.Signature && NonNull.Signature->ReturnType &&
                NonNull.Signature->ReturnLocation.Kind ==
                    SourceABICarrierKind::IndirectResultPointer &&
                NonNull.Signature->ReturnComponents.empty() &&
                !sourceAggregateMembers(NonNull.Signature->ReturnType)
                     .empty()) {
              const auto Size = NonNull.Signature->ReturnType->Size;
              const auto &Location = NonNull.Signature->ReturnLocation;
              const auto Buffer = Read(
                  NdVar::reg(Location.RegisterOffset, Location.ValueBytes));
              const auto Stack = Read(NdVar::reg(TRI.StackPointer, 8));
              if (Size && Buffer && Stack &&
                  Buffer->TheKind == Value::Kind::Frame &&
                  Stack->TheKind == Value::Kind::Frame) {
                const auto Offset = static_cast<int64_t>(Buffer->Number);
                const auto StackOffset = static_cast<int64_t>(Stack->Number);
                if (!State.FrameEscaped && Offset >= StackOffset &&
                    Offset <= -static_cast<int64_t>(Size) &&
                    State.typedFrameRangePrivate(Offset, Size)) {
                  Signature = *NonNull.Signature;
                  ObjCIndirectResultStorage =
                      SourceCallTypeHint::ObjCIndirectResultStorageEvidence{
                          Function.Entry, Offset, Size};
                }
              }
            }
          }
          // Forwarding inference below observes only complete integer
          // carriers. A declaration using floating registers or aggregate
          // components already identifies the actual arguments; unrelated
          // values left in integer registers cannot contradict that ABI.
          const bool IntegerForwardingABI =
              !Signature ||
              std::all_of(Signature->Parameters.begin(),
                          Signature->Parameters.end(), [](const auto &P) {
                            return P.Location.Kind ==
                                       SourceABICarrierKind::IntegerRegister &&
                                   P.Location.ValueBytes == 8 &&
                                   P.Components.empty();
                          });
          if (!Qualified && IntegerForwardingABI &&
              Target->Name == "objc_msgSend") {
            const auto Caller = objcMethodSourceTypeHint(Image, Function.Entry);
            const auto SourceParameter =
                [&](const Value &V) -> std::optional<unsigned> {
              if (!Caller || V.TheKind != Value::Kind::SourceParameter ||
                  V.SourceMethodEntry != Function.Entry)
                return std::nullopt;
              std::optional<unsigned> Result;
              for (unsigned I = 0; I < Caller->Parameters.size(); ++I)
                if (std::tie(Caller->Parameters[I].Location.Kind,
                             Caller->Parameters[I].Location.RegisterOffset,
                             Caller->Parameters[I].Location.EntryStackOffset,
                             Caller->Parameters[I].Location.ValueBytes,
                             Caller->Parameters[I].Location.ExtendTo32Bits) ==
                    std::tie(V.SourceLocation.Kind,
                             V.SourceLocation.RegisterOffset,
                             V.SourceLocation.EntryStackOffset,
                             V.SourceLocation.ValueBytes,
                             V.SourceLocation.ExtendTo32Bits)) {
                  if (Result)
                    return std::nullopt;
                  Result = I;
                }
              return Result;
            };
            const auto &Ops = Block.Ops;
            const auto &Return = Ops.back();
            const bool DirectReturn =
                OpIndex + 2 == Ops.size() && Return.Opcode == NdOp::RETURN;
            bool ExactReturn = false;
            if (Caller && Caller->ReturnType && DirectReturn) {
              if (Caller->ReturnType->Kind == NdTypeKind::Void)
                ExactReturn = Return.NumInputs == 1 && Op.Output.Size == 8 &&
                              Return.Inputs[0] == Op.Output;
              else if (Caller->ReturnComponents.empty() &&
                       Caller->ReturnLocation.Kind ==
                           SourceABICarrierKind::IntegerRegister &&
                       Caller->ReturnLocation.ValueBytes == 8 &&
                       Return.NumInputs == 1)
                ExactReturn =
                    Return.Inputs[0] ==
                    NdVar::reg(Caller->ReturnLocation.RegisterOffset, 8);
            }
            const auto Self =
                Read(NdVar::reg(ArgumentRegister(TRI.IntParamRegs[0]), 8));
            const auto ReceiverParameter =
                Self ? SourceParameter(*Self) : std::nullopt;
            const size_t ArgumentCount = std::count(
                Target->Selector.begin(), Target->Selector.end(), ':');
            if (ExactReturn && ReceiverParameter &&
                ArgumentCount <= TRI.IntParamRegs.size() - 2) {
              SourceCallTypeHint::SelectorForwardingEvidence Evidence;
              Evidence.MethodEntry = Function.Entry;
              Evidence.ReceiverSourceParameter = *ReceiverParameter;
              bool ExactArguments = true;
              for (size_t I = 0; I < ArgumentCount; ++I) {
                const auto Argument = Read(
                    NdVar::reg(ArgumentRegister(TRI.IntParamRegs[I + 2]), 8));
                const auto Parameter =
                    Argument ? SourceParameter(*Argument) : std::nullopt;
                if (!Parameter) {
                  ExactArguments = false;
                  break;
                }
                Evidence.ArgumentSourceParameters.push_back(*Parameter);
              }
              if (ExactArguments) {
                const auto Reconstructed = objcMethodForwardingSourceTypeHint(
                    Image, Target->Selector, Evidence);
                if (Reconstructed) {
                  SelectorForwardingContract = true;
                  Signature = objcSelectorSourceTypeHintForForwardingUse(
                      Image, Target->Selector, Evidence);
                  if (Signature)
                    SelectorForwardingUse = std::move(Evidence);
                }
              }
            }
          }
          if (!Signature && !Qualified && !SelectorForwardingContract)
            if (const auto Required =
                    localResultUse(Function, Index, OpIndex, TRI, Image)) {
              Signature = objcSelectorSourceTypeHintForResultUse(
                  Image, Target->Selector, Required->Location,
                  Required->TypeKind);
              if (Signature) {
                SelectorResultUse = Required->Location;
                SelectorResultTypeUse = Required->TypeKind;
              }
            }
          if (!Signature && !Qualified && !SelectorForwardingContract) {
            if (Self && Self->TheKind == Value::Kind::SourceParameter &&
                Self->SourceConsumedAsObject) {
              SourceCallTypeHint::SelectorArgumentTypeEvidence Evidence;
              Evidence.Parameter = 0;
              Evidence.MethodEntry = Self->SourceMethodEntry;
              Evidence.Source = Self->SourceLocation;
              Evidence.ConsumedAsObject = true;
              Signature = objcSelectorSourceTypeHintForArgumentTypeUse(
                  Image, Target->Selector, Evidence);
              if (Signature)
                SelectorArgumentTypeUse = Evidence;
            }
          }
          if (!Signature && !Qualified && !SelectorForwardingContract) {
            for (size_t Parameter = 2; Parameter < TRI.IntParamRegs.size();
                 ++Parameter) {
              const auto Argument = Read(
                  NdVar::reg(ArgumentRegister(TRI.IntParamRegs[Parameter]), 8));
              if (!Argument ||
                  Argument->TheKind != Value::Kind::SourceParameter)
                continue;
              SourceCallTypeHint::SelectorArgumentTypeEvidence Evidence;
              Evidence.Parameter = static_cast<unsigned>(Parameter);
              Evidence.MethodEntry = Argument->SourceMethodEntry;
              Evidence.Source = Argument->SourceLocation;
              Evidence.ConsumedAsObject = Argument->SourceConsumedAsObject;
              auto Candidate = objcSelectorSourceTypeHintForArgumentTypeUse(
                  Image, Target->Selector, Evidence);
              if (!Candidate)
                continue;
              if (SelectorArgumentTypeUse) {
                Signature.reset();
                SelectorArgumentTypeUse.reset();
                break;
              }
              Signature = std::move(Candidate);
              SelectorArgumentTypeUse = Evidence;
            }
          }
          if (!Signature && !Qualified && !SelectorForwardingContract) {
            for (size_t Parameter = 2; Parameter < TRI.IntParamRegs.size();
                 ++Parameter) {
              const auto Argument = Read(
                  NdVar::reg(ArgumentRegister(TRI.IntParamRegs[Parameter]), 8));
              if (!Argument || Argument->TheKind != Value::Kind::Frame)
                continue;
              const int64_t Offset = static_cast<int64_t>(Argument->Number);
              SourceCallTypeHint::SelectorArgumentStorageEvidence Evidence;
              Evidence.Parameter = static_cast<unsigned>(Parameter);
              Evidence.FrameOffset = Offset;
              auto Candidate = objcSelectorSourceTypeHintForArgumentStorageUse(
                  Image, Target->Selector, Evidence);
              if (!Candidate)
                continue;
              if (SelectorArgumentStorageUse) {
                Signature.reset();
                SelectorArgumentStorageUse.reset();
                break;
              }
              Signature = std::move(Candidate);
              SelectorArgumentStorageUse = Evidence;
            }
          }
          // Indirect records remain private candidates until the shared
          // whole-function copy proof qualifies them after dataflow converges.
          if (Signature) {
            SourceCallTypeHint Hint;
            Hint.CallKind = Target->Name == "objc_msgSendSuper2"
                                ? SourceCallTypeHint::Kind::ObjCSuper2
                                : SourceCallTypeHint::Kind::ObjCMessage;
            Hint.Signature = std::move(*Signature);
            Hint.TargetAddress =
                V && V->TheKind == Value::Kind::Number ? V->Number : 0;
            Hint.TargetName = Target->Name;
            Hint.Selector = Target->Selector;
            Hint.SelectorReferenceAddress = Target->SelectorSlot;
            Hint.SelectorResultUse = SelectorResultUse;
            Hint.SelectorResultTypeUse = SelectorResultTypeUse;
            Hint.SelectorArgumentTypeUse = SelectorArgumentTypeUse;
            Hint.SelectorForwardingUse = SelectorForwardingUse;
            Hint.SelectorArgumentStorageUse = SelectorArgumentStorageUse;
            Hint.ObjCIndirectResultStorage = ObjCIndirectResultStorage;
            if (Qualified)
              Hint.Receiver = std::move(Receiver);
            BlockHints.emplace(Op.Addr, std::move(Hint));
          } else if (Target->Name == "objc_msgSend" &&
                     !SelectorForwardingContract) {
            const auto Declaration =
                objcSelectorFormatDeclaration(Image, Target->Selector);
            if (Declaration) {
              const auto &Location =
                  Declaration->Signature
                      .Parameters[Declaration->FormatParameter]
                      .Location;
              auto Format =
                  Location.Kind == SourceABICarrierKind::IntegerRegister
                      ? Read(NdVar::reg(
                            ArgumentRegister(Location.RegisterOffset), 8))
                      : std::nullopt;
              std::optional<SourceCallTypeHint> Hint;
              if (Format && Format->TheKind == Value::Kind::Number)
                Hint = objcFormattedSourceCallHint(Image, Target->Selector,
                                                   Format->Number);
              else if (Format && Format->TheKind == Value::Kind::NumberSet) {
                std::vector<va_t> Candidates{Format->Number};
                Candidates.insert(Candidates.end(),
                                  Format->AlternativeNumbers.begin(),
                                  Format->AlternativeNumbers.end());
                Hint = objcFormattedSourceCallHint(Image, Target->Selector,
                                                   Candidates);
              }
              if (Hint) {
                Hint->TargetAddress =
                    V && V->TheKind == Value::Kind::Number ? V->Number : 0;
                Hint->SelectorReferenceAddress = Target->SelectorSlot;
                BlockHints.emplace(Op.Addr, std::move(*Hint));
              }
            }
            if (!BlockHints.count(Op.Addr) && Receiver &&
                Target->SelectorSlot && V &&
                V->TheKind == Value::Kind::Number &&
                objcSentinelReceiverValid(Image, Target->Selector, *Receiver)) {
              const auto Objects = [&]() -> std::optional<std::vector<va_t>> {
                const auto Object =
                    [&](const Value &Value) -> std::optional<va_t> {
                  if (Value.TheKind == Value::Kind::Number && Value.Number &&
                      readObjCConstantString(Image, Value.Number))
                    return Value.Number;
                  if (Value.TheKind == Value::Kind::ImportedObject &&
                      Value.Number &&
                      darwinDeclaredSourceDataObject(Image, Value.Number))
                    return Value.Number;
                  return std::nullopt;
                };
                const auto First =
                    Read(NdVar::reg(ArgumentRegister(TRI.IntParamRegs[2]), 8));
                if (!First)
                  return std::nullopt;
                // sentinel(0,1) permits firstObject itself to be nil. Do not
                // require SP, inspect a tail slot, or introduce a tail load.
                if (First->TheKind == Value::Kind::Number && !First->Number)
                  return std::vector<va_t>{};
                const auto FirstObject = Object(*First);
                if (!FirstObject)
                  return std::nullopt;
                const auto Stack = Read(NdVar::reg(TRI.StackPointer, 8));
                if (!Stack || Stack->TheKind != Value::Kind::Frame ||
                    State.FrameEscaped)
                  return std::nullopt;
                const int64_t Base = static_cast<int64_t>(Stack->Number);
                std::vector<va_t> Result{*FirstObject};
                for (;;) {
                  const int64_t Offset =
                      Base + 8 * static_cast<int64_t>(Result.size() - 1);
                  const auto Slot = State.FrameSlots.find({Offset, 8U});
                  if (Slot == State.FrameSlots.end())
                    return std::nullopt;
                  if (Slot->second.TheKind == Value::Kind::Number &&
                      !Slot->second.Number)
                    return Result; // No reads beyond the first definite nil.
                  const auto Next = Object(Slot->second);
                  if (Result.size() ==
                          ::neverd::limits::loader::
                              kObjCCallHintsSourceCallCandidatesTransferObjcMsgSendObjectsResultSizeLimit ||
                      !Next)
                    return std::nullopt;
                  Result.push_back(*Next);
                }
              }();
              if (Objects)
                if (auto Hint = objcSelectorStubSentinelSourceCallHint(
                        Image, V->Number, *Receiver, *Objects))
                  BlockHints.emplace(Op.Addr, std::move(*Hint));
            }
          }
        }
        // Only a bound Darwin ABI establishes which ordinary physical views
        // survive. A returning call must restore SP; typed frame spills below
        // every frame address visible to an unknown convention remain private.
        auto Bound = BlockHints.find(Op.Addr);
        if (Bound != BlockHints.end() && Target && Target->ArgumentCopy) {
          auto &Signature = Bound->second.Signature;
          std::string Error;
          SourceParameterTypeHint *Parameter = nullptr;
          for (auto &P : Signature.Parameters)
            if (P.Location.Kind == SourceABICarrierKind::IntegerRegister &&
                P.Location.RegisterOffset ==
                    Target->ArgumentCopy->DestinationRegister &&
                P.Location.ValueBytes == 8 && P.Components.empty())
              Parameter = &P;
          if (Bound->second.CallKind != SourceCallTypeHint::Kind::ObjCMessage ||
              !Parameter) {
            BlockHints.erase(Bound);
            Bound = BlockHints.end();
          } else {
            Parameter->Location.RegisterOffset =
                Target->ArgumentCopy->SourceRegister;
            if (!validateSourceABI(Signature, Error)) {
              BlockHints.erase(Bound);
              Bound = BlockHints.end();
            }
          }
        }
        std::optional<ObjCReceiverTypeHint> ReturnedReceiver;
        std::vector<std::pair<std::pair<int64_t, unsigned>, Value>>
            OutParameterReceivers;
        if (Bound != BlockHints.end() &&
            Bound->second.CallKind == SourceCallTypeHint::Kind::ObjCMessage &&
            Bound->second.Receiver)
          ReturnedReceiver = objcReceiverCallResultTypeHint(
              Image, *Bound->second.Receiver, Bound->second.Selector);
        if (Bound != BlockHints.end() && SuperInitReceiver &&
            Bound->second.CallKind == SourceCallTypeHint::Kind::ObjCSuper2 &&
            Bound->second.Signature.ReturnType &&
            Bound->second.Signature.ReturnType->Kind == NdTypeKind::Ptr)
          ReturnedReceiver = std::move(SuperInitReceiver);
        std::optional<std::pair<int64_t, ObjCReceiverTypeHint>> EnumeratedItems;
        if (Bound != BlockHints.end() &&
            Bound->second.CallKind == SourceCallTypeHint::Kind::ObjCMessage &&
            Bound->second.Selector ==
                "countByEnumeratingWithState:objects:count:" &&
            Bound->second.Receiver &&
            Bound->second.Receiver->Origin ==
                ObjCReceiverTypeHint::OriginKind::MethodParameter &&
            Bound->second.Receiver->Steps.empty() &&
            Bound->second.Receiver->ClassName == "NSEnumerator") {
          const auto StateAddress =
              Read(NdVar::reg(ArgumentRegister(TRI.IntParamRegs[2]), 8));
          const auto BufferAddress =
              Read(NdVar::reg(ArgumentRegister(TRI.IntParamRegs[3]), 8));
          const auto Count =
              Read(NdVar::reg(ArgumentRegister(TRI.IntParamRegs[4]), 8));
          if (StateAddress && BufferAddress && Count &&
              StateAddress->TheKind == Value::Kind::Frame &&
              BufferAddress->TheKind == Value::Kind::Frame &&
              Count->TheKind == Value::Kind::Number && Count->Number == 16) {
            const auto Base = static_cast<int64_t>(StateAddress->Number);
            const auto Buffer = static_cast<int64_t>(BufferAddress->Number);
            if (Base >=
                    -::neverd::limits::loader::kObjCCallHintsFrameOffsetLimit &&
                Base <=
                    ::neverd::limits::loader::kObjCCallHintsFrameOffsetLimit -
                        40 &&
                Buffer >= Base + 40 &&
                Buffer <=
                    ::neverd::limits::loader::kObjCCallHintsFrameOffsetLimit -
                        16 * 8) {
              auto Element = *Bound->second.Receiver;
              ObjCReceiverTypeHint::TypeStep Step;
              Step.TheKind =
                  ObjCReceiverTypeHint::TypeStep::Kind::FastEnumerationElement;
              Element.Steps.push_back(std::move(Step));
              if (objcReceiverTypeHintValid(Image, Element))
                EnumeratedItems.emplace(Base + 8, std::move(Element));
            }
          }
        }
        if (Bound != BlockHints.end() &&
            Bound->second.CallKind == SourceCallTypeHint::Kind::ObjCMessage &&
            Bound->second.SelectorReferenceAddress) {
          const auto Stack = Read(NdVar::reg(TRI.StackPointer, 8));
          for (unsigned Parameter = 2;
               Stack && Stack->TheKind == Value::Kind::Frame &&
               Parameter < Bound->second.Signature.Parameters.size();
               ++Parameter) {
            const auto Class = objcSelectorOutParameterClass(
                Image, Bound->second.Selector, Parameter);
            const auto &Location =
                Bound->second.Signature.Parameters[Parameter].Location;
            if (!Class ||
                Location.Kind != SourceABICarrierKind::IntegerRegister ||
                Location.ValueBytes != 8)
              continue;
            const auto Address = Read(NdVar::reg(Location.RegisterOffset, 8));
            if (!Address || Address->TheKind != Value::Kind::Frame)
              continue;
            const auto Offset = static_cast<int64_t>(Address->Number);
            const auto Initial = State.FrameSlots.find({Offset, 8});
            const auto Declared =
                State.DeclaredObjectFrameSlots.find({Offset, 8});
            const bool InitializedNil =
                Initial != State.FrameSlots.end() &&
                Initial->second.TheKind == Value::Kind::Number &&
                !Initial->second.Number;
            const bool FreshlyInitializedNil =
                State.FreshNilFrameSlots.count({Offset, 8});
            const bool AlreadyDeclared =
                Declared != State.DeclaredObjectFrameSlots.end() &&
                Declared->second.TheKind == Value::Kind::Receiver &&
                Declared->second.Object &&
                Declared->second.Object->Origin ==
                    ObjCReceiverTypeHint::OriginKind::OutParameter &&
                Declared->second.Object->ClassName == *Class;
            if ((!InitializedNil && !FreshlyInitializedNil &&
                 !AlreadyDeclared) ||
                Offset < static_cast<int64_t>(Stack->Number) || Offset > -8)
              continue;
            ObjCReceiverTypeHint Receiver;
            Receiver.Origin = ObjCReceiverTypeHint::OriginKind::OutParameter;
            Receiver.Address = Bound->second.SelectorReferenceAddress;
            Receiver.ClassName = *Class;
            Receiver.OutParameters.push_back(
                {Bound->second.SelectorReferenceAddress, Bound->second.Selector,
                 Parameter});
            OutParameterReceivers.push_back(
                {{Offset, 8},
                 Value{Value::Kind::Receiver, 0, {}, std::move(Receiver)}});
          }
        }
        const bool AuthenticatedMessageDispatch =
            Target && (Target->Name == "objc_msgSend" ||
                       Target->Name == "objc_msgSendSuper2");
        bool AuthenticatedLocalCall = false;
        if (Image.Arch == Arch::AArch64 && !Target && Op.Opcode == NdOp::CALL &&
            V && V->TheKind == Value::Kind::Number &&
            llvm::any_of(Values, [&](const auto &Entry) {
              const auto &[Space, Offset, Size] = Entry.first;
              const auto &Fact = Entry.second;
              return Space == VnodeSpace::REG &&
                     TRI.isCallPreserved(Offset, Size) &&
                     (Fact.TheKind == Value::Kind::Receiver ||
                      (Fact.TheKind == Value::Kind::SourceParameter &&
                       Fact.Object.has_value()));
            })) {
          const auto Site = sourceCallOccurrenceKey(Op);
          if (Site && Site->StaticTarget && *Site->StaticTarget == V->Number) {
            if (!LocalCalls)
              LocalCalls.emplace(sourceLocalCalls(Image, Function));
            AuthenticatedLocalCall =
                LocalCalls->count(*Site) &&
                Image.hasAuthenticatedFunctionEntryAt(V->Number) &&
                !Image.isImportStubAt(V->Number);
          }
        }
        Clobber(Bound != BlockHints.end() ? &Bound->second.Signature : nullptr,
                AuthenticatedMessageDispatch || AuthenticatedLocalCall);
        if (EnumeratedItems)
          State.FastEnumItems[{EnumeratedItems->first, 8}] =
              std::move(EnumeratedItems->second);
        for (auto &[Slot, Fact] : OutParameterReceivers)
          State.DeclaredObjectFrameSlots[Slot] = std::move(Fact);
        if (State.DeclaredObjectFrameSlots.size() >
            ::neverd::limits::loader::
                kObjCCallHintsSourceCallCandidatesTransferStateDeclaredObjectFrameSlotsSizeLimit)
          return std::nullopt;
        if (ReturnedReceiver) {
          const auto &Location = Bound->second.Signature.ReturnLocation;
          if (Location.Kind == SourceABICarrierKind::IntegerRegister &&
              Location.ValueBytes == 8)
            Values.emplace(
                key(NdVar::reg(Location.RegisterOffset, 8)),
                Value{
                    Value::Kind::Receiver, 0, {}, std::move(ReturnedReceiver)});
        }
        continue;
      }
      const bool PlainMemory =
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
      if (Op.Output.Size && CopiedBlockInput(Op.Output)) {
        const auto Overwritten = Read(Op.Output);
        if (Op.Output.Size != 8 || !Overwritten || !Overwritten->Block)
          State.forgetCopiedBlocks();
      }
      bool UsesCopiedBlock = false;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        UsesCopiedBlock |= CopiedBlockInput(Op.Inputs[I]);
      const bool KeepsBlockIdentity =
          Op.Output.Size == 8 &&
          ((Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Inputs[0].Size == 8) ||
           ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
            Op.NumInputs == 2 && Op.Inputs[0].Size == 8 &&
            Op.Inputs[1].Size == 8));
      const bool ReadsBlockField = Op.Opcode == NdOp::LOAD &&
                                   Op.NumInputs == 1 &&
                                   Op.Inputs[0].Size == 8 && PlainMemory;
      if (UsesCopiedBlock && !KeepsBlockIdentity && !ReadsBlockField)
        State.forgetCopiedBlocks();
      if (Op.Opcode == NdOp::STORE) {
        if (Op.NumInputs == 2 && State.mayBeFrame(Op.Inputs[1])) {
          State.escapeTypedFrameFrom(Read(Op.Inputs[1]));
          State.escapeFrame();
        }
        const auto Address = Op.NumInputs == 2 && PlainMemory
                                 ? Read(Op.Inputs[0])
                                 : std::nullopt;
        const auto Stack = Read(NdVar::reg(TRI.StackPointer, 8));
        const bool ImageStore =
            Address && Address->TheKind == Value::Kind::Number &&
            isFileBackedWritableImageRange(Image, Address->Number,
                                           Op.Inputs[1].Size);
        if (!ImageStore &&
            (!Address || Address->TheKind != Value::Kind::Frame ||
             State.FrameEscaped))
          State.forgetCopiedBlocks();
        if (!Address || Address->TheKind != Value::Kind::Frame || !Stack ||
            Stack->TheKind != Value::Kind::Frame) {
          if (!ImageStore) {
            State.FrameSlots.clear();
            State.escapeTypedFrame();
          }
        } else {
          const auto Offset = static_cast<int64_t>(Address->Number);
          const auto Size = Op.Inputs[1].Size;
          const auto Stored = Read(Op.Inputs[1]);
          std::optional<Value> NilCompatibleDeclaration;
          if (Stored && Size == 8 && Stored->TheKind == Value::Kind::Number &&
              !Stored->Number) {
            const auto Declared =
                State.DeclaredObjectFrameSlots.find({Offset, Size});
            if (Declared != State.DeclaredObjectFrameSlots.end())
              NilCompatibleDeclaration = Declared->second;
          }
          State.invalidateTypedFrameRange(Offset, Size);
          if (Stored && Size == 8 && Stored->TheKind == Value::Kind::Number &&
              !Stored->Number &&
              Offset >= static_cast<int64_t>(Stack->Number) && Offset <= -8)
            State.FreshNilFrameSlots.emplace(Offset, Size);
          if (NilCompatibleDeclaration)
            State.DeclaredObjectFrameSlots[{Offset, Size}] =
                std::move(*NilCompatibleDeclaration);
          if (Stored && Size == 8 &&
              (Stored->TheKind == Value::Kind::Receiver ||
               Stored->TheKind == Value::Kind::Selector ||
               Stored->TheKind == Value::Kind::SourceParameter) &&
              Offset >= static_cast<int64_t>(Stack->Number) &&
              Offset <= -static_cast<int64_t>(Size) &&
              State.typedFrameRangePrivate(Offset, Size))
            State.TypedFrameSlots[{Offset, Size}] = *Stored;
          if (State.TypedFrameSlots.size() >
                  ::neverd::limits::loader::
                      kObjCCallHintsSourceCallCandidatesTransferStateTypedFrameSlotsSizeLimit ||
              State.FreshNilFrameSlots.size() >
                  ::neverd::limits::loader::
                      kObjCCallHintsSourceCallCandidatesTransferStateFreshNilFrameSlotsSizeLimit)
            return std::nullopt;
          if (State.FrameEscaped)
            continue;
          State.invalidateFrameRange(Offset, Size);
          if (Stored && Size && Size <= 8 &&
              Offset >= static_cast<int64_t>(Stack->Number) &&
              Offset <= -static_cast<int64_t>(Size))
            State.FrameSlots[{Offset, Size}] = *Stored;
        }
        if (State.FrameSlots.size() >
                ::neverd::limits::loader::
                    kObjCCallHintsSourceCallCandidatesTransferStateFrameSlotsSizeLimit ||
            State.TypedFrameSlots.size() >
                ::neverd::limits::loader::
                    kObjCCallHintsSourceCallCandidatesTransferStateTypedFrameSlotsSizeLimit ||
            State.FreshNilFrameSlots.size() >
                ::neverd::limits::loader::
                    kObjCCallHintsSourceCallCandidatesTransferStateFreshNilFrameSlotsSizeLimit)
          return std::nullopt;
        continue;
      }
      if (Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
          Op.Opcode == NdOp::ATOMIC_CMPXCHG) {
        State.FrameSlots.clear();
        State.escapeTypedFrame();
        State.forgetCopiedBlocks();
        for (unsigned I = 1; I < Op.NumInputs; ++I)
          if (State.mayBeFrame(Op.Inputs[I]))
            State.escapeFrame();
      }
      bool FrameDerived = false;
      if (Op.Opcode != NdOp::LOAD && !OriginalLoad)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          FrameDerived |= State.mayBeFrame(Op.Inputs[I]);
      std::optional<Value> Out;
      std::optional<Value> LowImageBytes;
      // SIMD scalar loads can explicitly zero the upper vector lane. Keep
      // only the unchanged low eight-byte image recipe, not a 16-byte value
      // or a pointer fact manufactured by a widening conversion.
      if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
          Op.Inputs[0].Size == 8 && Op.Output.Size == 16) {
        const auto Input = Read(Op.Inputs[0]);
        if (Input && Input->TheKind == Value::Kind::ImageBytes)
          LowImageBytes = Input;
      }
      if (OriginalLoad) {
        const auto Instruction = aarch64AddressMemoryInstruction(
            Op.Inputs[kAddressMemoryWordOperand + 1].Offset);
        const auto Base = Read(Op.Inputs[kAddressMemoryBaseOperand + 1]);
        const auto Index = Read(Op.Inputs[kAddressMemoryIndexOperand + 1]);
        // A validated object layout bounds a field within that live object.
        // Keep only its declared receiver type on the normal continuation;
        // retain the original checked load and all of its possible faults.
        const auto Receiver = Base ? receiver(*Base) : std::nullopt;
        if (Receiver && Index && !Instruction->stackBase() &&
            Instruction->usesFullWidthIndex() &&
            Instruction->accessBytes() == kAddressMemoryPointerBytes &&
            !Instruction->indexShift()) {
          const auto Field =
              Index->TheKind == Value::Kind::Number
                  ? objcReceiverFieldTypeHint(
                        Image, *Receiver,
                        Instruction->addressOffset(Index->Number))
              : Instruction->hasRegisterIndex() &&
                      Index->TheKind == Value::Kind::IvarOffset
                  ? objcReceiverIvarTypeHint(Image, *Receiver, Index->Number)
                  : std::nullopt;
          if (Field)
            Out = Value{Value::Kind::Receiver, 0, {}, *Field};
        }
      } else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
        Out = Read(Op.Inputs[0]);
      else if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 &&
               Op.Output.Size == Op.Inputs[1].Size &&
               Op.Output.Size == Op.Inputs[2].Size) {
        const auto TrueValue = Read(Op.Inputs[1]);
        const auto FalseValue = Read(Op.Inputs[2]);
        if (TrueValue && FalseValue)
          Out = mergeNumberCandidates(*TrueValue, *FalseValue);
      } else if ((Op.Opcode == NdOp::INT_ZEXT || Op.Opcode == NdOp::INT_SEXT) &&
                 Op.NumInputs == 1 && Op.Inputs[0].Size == 4 &&
                 Op.Output.Size == 8) {
        const auto Input = Read(Op.Inputs[0]);
        // Validated runtime field offsets are bounded by the instance layout.
        // Preserve the identity only for the exact 32-bit offset carrier.
        if (Input && Input->TheKind == Value::Kind::IvarOffset) {
          const auto Ref = Image.ObjCSourceReferences.find(Input->Number);
          if (Ref != Image.ObjCSourceReferences.end() && Ref->second.Size == 4)
            Out = Input;
        } else if (Input && Input->TheKind == Value::Kind::Number &&
                   Op.Opcode == NdOp::INT_ZEXT) {
          Out = Value{Value::Kind::Number, uint32_t(Input->Number)};
        }
      } else if (Op.Opcode == NdOp::INT_LEFT && Op.NumInputs == 2 &&
                 Op.Output.Size == 8 && Op.Inputs[0].Size == 8) {
        const auto Shift = Read(Op.Inputs[1]);
        if (Shift && Shift->TheKind == Value::Kind::Number &&
            Shift->Number == 3)
          Out = Value{Value::Kind::FastEnumScaledIndex};
      } else if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
                 Op.NumInputs == 2) {
        auto A = Read(Op.Inputs[0]);
        auto B = Read(Op.Inputs[1]);
        // LowIR uses a narrow unsigned immediate for ordinary SP adjustments
        // (for example AArch64 SUB Xsp, #96 carries a four-byte constant).
        // Preserve the full pointer lane; the bounded numeric offset need not
        // itself occupy an eight-byte carrier.
        if (A && B && Op.Output.Size == 8 &&
            ((A->TheKind == Value::Kind::Frame && Op.Inputs[0].Size == 8 &&
              B->TheKind == Value::Kind::Number &&
              fitsUnsignedValue(B->Number, Op.Inputs[1].Size)) ||
             (Op.Opcode == NdOp::INT_ADD && B->TheKind == Value::Kind::Frame &&
              Op.Inputs[1].Size == 8 && A->TheKind == Value::Kind::Number &&
              fitsUnsignedValue(A->Number, Op.Inputs[0].Size)))) {
          if (B->TheKind == Value::Kind::Frame)
            std::swap(A, B);
          Out = adjustedFrame(*A, B->Number, Op.Opcode == NdOp::INT_SUB);
        } else if (A && B && Op.Opcode == NdOp::INT_ADD &&
                   Op.Output.Size == 8 && Op.Inputs[0].Size == 8 &&
                   Op.Inputs[1].Size == 8 &&
                   ((A->TheKind == Value::Kind::FastEnumItems && A->Object &&
                     B->TheKind == Value::Kind::FastEnumScaledIndex) ||
                    (B->TheKind == Value::Kind::FastEnumItems && B->Object &&
                     A->TheKind == Value::Kind::FastEnumScaledIndex))) {
          if (B->TheKind == Value::Kind::FastEnumItems)
            std::swap(A, B);
          Out = Value{Value::Kind::FastEnumElementAddress, 0, {}, A->Object};
        } else if (A && B && A->TheKind == Value::Kind::Number &&
                   B->TheKind == Value::Kind::Number)
          Out = Value{Value::Kind::Number,
                      Op.Opcode == NdOp::INT_ADD ? A->Number + B->Number
                                                 : A->Number - B->Number,
                      {}};
        else if (A && B && A->TheKind == Value::Kind::BlockContext &&
                 B->TheKind == Value::Kind::Number && Op.Output.Size == 8 &&
                 Op.Inputs[0].Size == 8 &&
                 fitsUnsignedValue(B->Number, Op.Inputs[1].Size) &&
                 B->Number <= (1u << 20) &&
                 A->Number <= (1u << 20) - B->Number &&
                 (Op.Opcode == NdOp::INT_ADD || A->Number >= B->Number)) {
          Out = *A;
          Out->Number = Op.Opcode == NdOp::INT_ADD ? A->Number + B->Number
                                                   : A->Number - B->Number;
        } else if (A && B && Op.Output.Size == 8 && Op.Inputs[0].Size == 8 &&
                   Op.Inputs[1].Size == 8 &&
                   A->TheKind == Value::Kind::CopiedBlock && A->Block &&
                   B->TheKind == Value::Kind::Number) {
          Out = adjustedFrame(*A, B->Number, Op.Opcode == NdOp::INT_SUB);
        } else if (A && B && Op.Opcode == NdOp::INT_ADD &&
                   Op.Output.Size == 8 && Op.Inputs[0].Size == 8 &&
                   Op.Inputs[1].Size == 8) {
          if (B->TheKind == Value::Kind::Receiver)
            std::swap(A, B);
          const auto Base = receiver(*A);
          const auto Field =
              !Base ? std::nullopt
              : B->TheKind == Value::Kind::Number
                  ? objcReceiverFieldTypeHint(Image, *Base, B->Number)
              : B->TheKind == Value::Kind::IvarOffset
                  ? objcReceiverIvarTypeHint(Image, *Base, B->Number)
                  : std::nullopt;
          if (Field)
            Out = Value{Value::Kind::FieldAddress, 0, {}, *Field};
        }
      } else if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1) {
        auto Address = Read(Op.Inputs[0]);
        if (Address && Address->TheKind == Value::Kind::CopiedBlock &&
            Address->Block && Address->Number == 16 && PlainMemory &&
            Op.Output.Size == 8) {
          Out = *Address;
          Out->TheKind = Value::Kind::BlockInvoke;
          Out->Number = 0;
        } else if (Address && Address->TheKind == Value::Kind::BlockContext &&
                   PlainMemory && Op.Output.Size == 8 && BlockCaptures) {
          const auto Capture = BlockCaptures->find(Address->Number);
          if (Capture != BlockCaptures->end()) {
            auto Root = Capture->second;
            Root.BlockCaptureOffset = Address->Number;
            Out = Value{Value::Kind::Receiver, 0, {}, std::move(Root)};
          }
        } else if (Address &&
                   Address->TheKind == Value::Kind::FastEnumElementAddress &&
                   Address->Object && PlainMemory && Op.Output.Size == 8) {
          Out = Value{Value::Kind::Receiver, 0, {}, Address->Object};
        } else if (Address && Address->TheKind == Value::Kind::Frame &&
                   PlainMemory) {
          const auto Slot = std::pair{static_cast<int64_t>(Address->Number),
                                      unsigned(Op.Output.Size)};
          const auto Element = State.FastEnumItems.find(Slot);
          const auto Declared = State.DeclaredObjectFrameSlots.find(Slot);
          const auto Typed = State.TypedFrameSlots.find(Slot);
          if (Element != State.FastEnumItems.end())
            Out = Value{Value::Kind::FastEnumItems, 0, {}, Element->second};
          else if (Declared != State.DeclaredObjectFrameSlots.end())
            Out = Declared->second;
          else if (Typed != State.TypedFrameSlots.end() &&
                   State.typedFrameRangePrivate(Slot.first, Slot.second))
            Out = Typed->second;
          else if (!State.FrameEscaped) {
            const auto Found = State.FrameSlots.find(Slot);
            if (Found != State.FrameSlots.end())
              Out = Found->second;
          }
        } else if (Address && Address->TheKind == Value::Kind::FieldAddress &&
                   Op.Output.Size == 8 && Address->Object)
          Out = Value{Value::Kind::Receiver, 0, {}, Address->Object};
        else if (Address && Address->TheKind == Value::Kind::Receiver &&
                 Op.Output.Size == 8) {
          const auto Field =
              objcReceiverFieldTypeHint(Image, *Address->Object, 0);
          if (Field)
            Out = Value{Value::Kind::Receiver, 0, {}, *Field};
        } else if (Address && Address->TheKind == Value::Kind::Import &&
                   Op.Output.Size == 8 &&
                   darwinDeclaredSourceDataObject(Image, Address->Number)) {
          Out = Value{Value::Kind::ImportedObject, Address->Number,
                      Address->Name};
        } else if (Address && Address->TheKind == Value::Kind::Number) {
          auto Ref = Image.ObjCSourceReferences.find(Address->Number);
          if (Ref != Image.ObjCSourceReferences.end() &&
              Ref->second.Address == Address->Number &&
              Ref->second.TheKind == ObjCSourceReference::Kind::IvarOffset &&
              (Ref->second.Size == 4 || Ref->second.Size == 8) &&
              Op.Output.Size == Ref->second.Size)
            Out = Value{Value::Kind::IvarOffset, Address->Number, {}};
          else if (Op.Output.Size == 8) {
            if (Ref != Image.ObjCSourceReferences.end() &&
                Ref->second.TheKind == ObjCSourceReference::Kind::Selector &&
                Ref->second.Size == 8)
              Out = Value{Value::Kind::Selector, 0, Ref->second.Name};
            else if (Ref != Image.ObjCSourceReferences.end() &&
                     Ref->second.TheKind == ObjCSourceReference::Kind::Class &&
                     Ref->second.Size == 8 &&
                     Ref->second.Address == Address->Number &&
                     !Ref->second.Name.empty())
              Out = Value{Value::Kind::Receiver,
                          0,
                          {},
                          ObjCReceiverTypeHint{
                              ObjCReceiverTypeHint::OriginKind::ClassReference,
                              Address->Number, Ref->second.Name, true}};
            else if (auto Name = importAt(Image, Address->Number);
                     !Name.empty())
              Out =
                  Value{Value::Kind::Import, Address->Number, std::move(Name)};
            else if (const auto Data =
                         darwinRuntimeGlobalAddressHint(Image, Address->Number);
                     Data) {
              if (Data->TargetName == "_NSConcreteStackBlock")
                Out = Value{Value::Kind::BlockIsa, Address->Number};
              else if (darwinDeclaredSourceDataObject(Image, Address->Number))
                Out = Value{Value::Kind::Import, Address->Number,
                            Data->TargetName};
            }
          }
          if (!Out && PlainMemory && Op.Output.Size && Op.Output.Size <= 8)
            Out = Value{Value::Kind::ImageBytes, Address->Number};
        }
      }
      if (!Op.Output.Size)
        continue;
      if (UsesCopiedBlock && KeepsBlockIdentity && (!Out || !Out->Block))
        State.forgetCopiedBlocks();
      if (!State.writeFrameBytes(Op.Output, FrameDerived))
        return std::nullopt;
      // Kill all overlapping physical aliases, not just the queried width.
      for (auto It = Values.begin(); It != Values.end();)
        if (std::get<0>(It->first) == Op.Output.Space &&
            std::get<1>(It->first) < Op.Output.Offset + Op.Output.Size &&
            Op.Output.Offset < std::get<1>(It->first) + std::get<2>(It->first))
          It = Values.erase(It);
        else
          ++It;
      if (Out && Op.Output.Size <= 8) {
        if (Out->TheKind == Value::Kind::Number) {
          if (Op.Output.Size < 8)
            Out->Number &= (uint64_t(1) << (Op.Output.Size * 8)) - 1;
          Values.emplace(key(Op.Output), std::move(*Out));
        } else if (Op.Output.Size == 8 ||
                   (Out->TheKind == Value::Kind::IvarOffset &&
                    Op.Output.Size == 4 &&
                    Image.ObjCSourceReferences.at(Out->Number).Size == 4))
          Values.emplace(key(Op.Output), std::move(*Out));
        if (Values.size() >
            ::neverd::limits::loader::
                kObjCCallHintsSourceCallCandidatesTransferValuesSizeLimit)
          return std::nullopt;
      }
      if (LowImageBytes) {
        auto Prefix = Op.Output;
        Prefix.Size = 8;
        Values.emplace(key(Prefix), std::move(*LowImageBytes));
        if (Values.size() >
            ::neverd::limits::loader::
                kObjCCallHintsSourceCallCandidatesTransferValuesSizeLimit)
          return std::nullopt;
      }
      if (Op.Output.isReg() && Op.Output.Offset < TRI.StackPointer + 8 &&
          TRI.StackPointer < Op.Output.Offset + Op.Output.Size) {
        const auto Stack = Read(NdVar::reg(TRI.StackPointer, 8));
        if (!Stack || Stack->TheKind != Value::Kind::Frame) {
          State.FrameSlots.clear();
          State.escapeTypedFrame();
        } else {
          const auto Begin = static_cast<int64_t>(Stack->Number);
          for (auto It = State.FrameSlots.begin();
               It != State.FrameSlots.end();)
            if (It->first.first < Begin)
              It = State.FrameSlots.erase(It);
            else
              ++It;
          for (auto It = State.TypedFrameSlots.begin();
               It != State.TypedFrameSlots.end();)
            if (It->first.first < Begin)
              It = State.TypedFrameSlots.erase(It);
            else
              ++It;
          for (auto It = State.DeclaredObjectFrameSlots.begin();
               It != State.DeclaredObjectFrameSlots.end();)
            if (It->first.first < Begin)
              It = State.DeclaredObjectFrameSlots.erase(It);
            else
              ++It;
          for (auto It = State.FreshNilFrameSlots.begin();
               It != State.FreshNilFrameSlots.end();)
            if (It->first < Begin)
              It = State.FreshNilFrameSlots.erase(It);
            else
              ++It;
        }
      }
    }
    for (auto It = Values.begin(); It != Values.end();)
      if (std::get<0>(It->first) == VnodeSpace::TEMP)
        It = Values.erase(It);
      else
        ++It;
    for (auto It = State.FrameBytes.begin(); It != State.FrameBytes.end();)
      if (It->first == VnodeSpace::TEMP)
        It = State.FrameBytes.erase(It);
      else
        ++It;
    return State;
  };
  std::vector<std::optional<Facts>> Exits(Count);
  std::vector<Hints> Bindings(Count);
  std::deque<size_t> Work;
  for (size_t I = 0; I < Count; ++I)
    if (Roots[I]) {
      Work.push_back(I);
      Queued[I] = true;
    }
  size_t Remaining =
      ::neverd::limits::loader::kObjCCallHintsSourceCallCandidatesRemaining;
  while (!Work.empty()) {
    const auto Index = Work.front();
    Work.pop_front();
    Queued[Index] = false;
    const auto Cost = std::max(size_t(1), Function.Blocks[Index].Ops.size());
    if (Cost > Remaining)
      return {}; // Never publish a partially converged proof.
    Remaining -= Cost;
    Facts Incoming;
    bool Initialized = Roots[Index];
    if (Function.Blocks[Index].StartAddr == Function.Entry &&
        !ExceptionalRoots[Index])
      Incoming = EntryFacts;
    for (size_t Parent : Parents[Index]) {
      if (!Exits[Parent])
        continue;
      if (!Initialized) {
        Incoming = *Exits[Parent];
        Initialized = true;
      } else {
        Incoming.merge(*Exits[Parent], Image);
      }
    }
    if (!Initialized)
      continue;
    if (Incoming.FrameBytes.size() >
        ::neverd::limits::loader::
            kObjCCallHintsSourceCallCandidatesIncomingFrameBytesSizeLimit)
      return {};
    Bindings[Index].clear();
    auto Out = Transfer(Index, std::move(Incoming), Bindings[Index]);
    if (!Out)
      return {};
    if (Exits[Index] && *Exits[Index] == *Out)
      continue;
    Exits[Index] = std::move(Out);
    for (size_t Child : Children[Index])
      if (!Queued[Child]) {
        Queued[Child] = true;
        Work.push_back(Child);
      }
  }
  for (auto &Block : Bindings)
    for (auto &[Address, Hint] : Block)
      if (CallOccurrences[Address] == 1) {
        if (Hint.Receiver &&
            Hint.Receiver->Origin ==
                ObjCReceiverTypeHint::OriginKind::NativeSwiftSelf) {
          for (const auto &B : Function.Blocks)
            for (const auto &Op : B.Ops)
              if (Op.Addr == Address && Op.Opcode == NdOp::CALL &&
                  Op.NumInputs == 1 && Op.Inputs[0].isConst())
                Hint.NativeSwiftReceiver = SourceCallOccurrenceKey{
                    Op.Addr, Op.Seq, Op.Opcode, Op.Inputs[0].Offset};
          if (!Hint.NativeSwiftReceiver)
            continue;
        }
        Result.emplace(Address, std::move(Hint));
      }
  return Result;
}
std::optional<SourceFrameEffects>
objcSuperSourceFrameEffects(const BinaryImage &Image,
                            const SourceCallTypeHint &Binding) {
  if ((Image.Arch != Arch::AArch64 && Image.Arch != Arch::X64) ||
      Binding.CallKind != SourceCallTypeHint::Kind::ObjCSuper2 ||
      Binding.TargetName != "objc_msgSendSuper2" || Binding.Selector.empty() ||
      Binding.WeakImport || Binding.DoesNotReturn)
    return std::nullopt;
  const auto Target = veneer(Image, Binding.TargetAddress);
  if (!Target || Target->Name != Binding.TargetName ||
      (!Target->Selector.empty() && Target->Selector != Binding.Selector))
    return std::nullopt;
  const auto Import = darwinRuntimeImport(Image, Target->ImportSlot);
  const auto Bind = Image.DyldBindSlots.find(Target->ImportSlot);
  const auto Declaration =
      Binding.Receiver
          ? objcSuperSourceTypeHint(Image, Binding.Selector, *Binding.Receiver)
                .Signature
          : objcSelectorSourceTypeHint(Image, Binding.Selector);
  if (!Import || *Import != "_objc_msgSendSuper2" ||
      Bind == Image.DyldBindSlots.end() ||
      Bind->second.Module != "/usr/lib/libobjc.A.dylib" ||
      std::find(Image.DynInfo.NeededLibs.begin(),
                Image.DynInfo.NeededLibs.end(),
                Bind->second.Module) == Image.DynInfo.NeededLibs.end() ||
      !Declaration || !equalSourceABIs(*Declaration, Binding.Signature))
    return std::nullopt;
  SourceFrameEffects Effects;
  Effects.ReadOnlyFrameParameters.emplace(0, 16);
  return sourceFrameEffectsMatchABI(Effects, Binding.Signature)
             ? std::optional(Effects)
             : std::nullopt;
}

static bool isCoreImageTransformValueCall(const SourceCallTypeHint &Hint) {
  return !Hint.NativeSwiftReceiver &&
         Hint.Selector == "imageByApplyingTransform:" &&
         Hint.Signature.Origin == SourceFunctionTypeHint::OriginKind::ObjCSDK &&
         Hint.Signature.ReturnType &&
         Hint.Signature.ReturnType->Kind == NdTypeKind::Ptr;
}

bool isObjCByValueCopyHint(const SourceCallTypeHint &Hint, va_t FunctionEntry,
                           Arch Architecture) {
  std::string Error;
  const bool Swift = Hint.NativeSwiftReceiver && Hint.Receiver &&
                     Hint.Receiver->Origin ==
                         ObjCReceiverTypeHint::OriginKind::NativeSwiftSelf &&
                     Hint.Receiver->Address == FunctionEntry;
  const bool ImageTransform = isCoreImageTransformValueCall(Hint);
  if (!Hint.ByValueCopy || (!Swift && !ImageTransform) ||
      Hint.CallKind != SourceCallTypeHint::Kind::ObjCMessage ||
      Hint.TargetName != "objc_msgSend" || Hint.Selector.empty() ||
      Hint.WeakImport || Hint.DoesNotReturn || Hint.Format ||
      Hint.NilTerminated || Architecture != Arch::AArch64 ||
      Hint.Signature.Architecture != Architecture ||
      !validateSourceABI(Hint.Signature, Error) ||
      Hint.Signature.Convention != SourceFunctionTypeHint::ConventionKind::C ||
      !Hint.Signature.ReturnType ||
      (Swift && Hint.Signature.ReturnType->Kind != NdTypeKind::Void) ||
      Hint.Signature.Parameters.size() != 3)
    return false;
  const auto &Copy = *Hint.ByValueCopy;
  const auto &Parameter = Hint.Signature.Parameters[2];
  return Copy.FunctionEntry == FunctionEntry &&
         (!Swift || Copy.Site == *Hint.NativeSwiftReceiver) &&
         Copy.Site.Opcode == NdOp::CALL && Copy.Site.StaticTarget &&
         Copy.Site.StaticTarget == Hint.TargetAddress && Copy.Parameter == 2 &&
         Parameter.IndirectByValue && Parameter.Type &&
         Parameter.Type->Kind == NdTypeKind::Struct &&
         Parameter.Type->Size == Copy.Bytes &&
         (Copy.Bytes == 48 || (Swift && Copy.Bytes == 128)) &&
         Copy.FrameOffset % 8 == 0 && Copy.FrameOffset >= -(1 << 20) &&
         Copy.FrameOffset <= -static_cast<int64_t>(Copy.Bytes) &&
         Parameter.Location.Kind == SourceABICarrierKind::IntegerRegister &&
         Parameter.Location.RegisterOffset == a64reg::X2 &&
         Parameter.Location.ValueBytes == 8 &&
         !Hint.Signature.Parameters[0].IndirectByValue &&
         !Hint.Signature.Parameters[1].IndirectByValue;
}

namespace {
std::optional<NativeSourceCalls> objcFrameCallContracts(
    const BinaryImage &Image, const LowFunc &Function,
    const std::map<va_t, SourceCallTypeHint> &Candidates,
    const std::map<va_t, SourceFunctionTypeHint> *NativeCallees) {
  size_t Budget =
      ::neverd::limits::loader::kObjCCallHintsObjcFrameCallContractsBudget;
  NativeSourceCalls Calls;
  size_t Count = 0;
  for (const auto &Block : Function.Blocks)
    for (const auto &Op : Block.Ops) {
      if (!Budget--)
        return std::nullopt;
      if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
        continue;
      const auto Site = nativeSourceCallKey(Op);
      if (!Site || Op.Opcode != NdOp::CALL || !Site->StaticTarget)
        return std::nullopt;
      NativeSourceCallContract Contract;
      const auto Found = Candidates.find(Op.Addr);
      if (Found != Candidates.end()) {
        const auto &Binding = Found->second;
        Contract.Signature = &Binding.Signature;
        Contract.PreservesSwiftErrorResult = swiftRuntimePreservesErrorResult(
            Image, *Site->StaticTarget, Binding);
        if (Binding.DoesNotReturn || Binding.WeakImport)
          return std::nullopt;
        if (hasIndirectSourceParameters(Binding.Signature)) {
          const bool ImageTransform = isCoreImageTransformValueCall(Binding);
          if ((!Binding.NativeSwiftReceiver && !ImageTransform) ||
              Binding.Signature.Parameters.size() != 3 ||
              !Binding.Signature.Parameters[2].IndirectByValue ||
              !Binding.Signature.ReturnType ||
              (!ImageTransform &&
               Binding.Signature.ReturnType->Kind != NdTypeKind::Void) ||
              ++Count > ::neverd::limits::loader::kMaxObjCByValueFrameCalls)
            return std::nullopt;
          Contract.ByValueFrameParameters.insert(2);
        } else if (Binding.CallKind == SourceCallTypeHint::Kind::ObjCSuper2) {
          const auto Effects = objcSuperSourceFrameEffects(Image, Binding);
          if (!Effects)
            return std::nullopt;
          static_cast<SourceFrameEffects &>(Contract) = *Effects;
        } else if (const auto Effects =
                       darwinMatrixSourceFrameEffects(Image, Binding)) {
          static_cast<SourceFrameEffects &>(Contract) = *Effects;
        } else if (Binding.Signature.ReturnLocation.Kind ==
                   SourceABICarrierKind::IndirectResultPointer) {
          return std::nullopt;
        }
      } else {
        if (!NativeCallees || *Site->StaticTarget == Function.Entry ||
            !Image.hasAuthenticatedFunctionEntryAt(*Site->StaticTarget))
          return std::nullopt;
        const auto ABI = NativeCallees->find(*Site->StaticTarget);
        if (ABI == NativeCallees->end() ||
            ABI->second.Origin !=
                SourceFunctionTypeHint::OriginKind::NativeAnalysis)
          return std::nullopt;
        Contract.Signature = &ABI->second;
      }
      if (!Calls.emplace(*Site, std::move(Contract)).second)
        return std::nullopt;
    }
  return Calls;
}

// These recipes interpret only complete words whose reaching byte identity
// was proved by SourceFrameAnalysis. The caller independently replays the
// entire original machine/LowIR before interpreting any recipe.
struct FrameHeaderWord {
  uint64_t Bits;
  enum class Kind { Scalar, Address, Load } TheKind;
};
std::optional<FrameHeaderWord>
frameHeaderWord(const BinaryImage &Image, const LowFunc &Function,
                const SourceFrameArgumentStorage &Storage, size_t Offset) {
  if (Offset > Storage.Bytes.size() || Storage.Bytes.size() - Offset < 8)
    return std::nullopt;
  uint64_t Constant = 0;
  bool AllConstants = true;
  for (unsigned I = 0; I < 8; ++I) {
    const auto &Byte = Storage.Bytes[Offset + I];
    if (!Byte.Initialized)
      return std::nullopt;
    AllConstants &= Byte.Constant.has_value();
    if (Byte.Constant)
      Constant |= uint64_t(*Byte.Constant) << (8 * I);
  }
  if (AllConstants)
    return FrameHeaderWord{Constant, FrameHeaderWord::Kind::Scalar};
  const auto &First = Storage.Bytes[Offset];
  if (!First.Definition || First.DefinitionByte)
    return std::nullopt;
  for (unsigned I = 0; I < 8; ++I)
    if (Storage.Bytes[Offset + I].Definition != First.Definition ||
        Storage.Bytes[Offset + I].DefinitionByte != I)
      return std::nullopt;
  const auto &Definition = *First.Definition;
  const auto Block =
      std::find_if(Function.Blocks.begin(), Function.Blocks.end(),
                   [&](const auto &B) { return B.Id == Definition.BlockId; });
  if (Block == Function.Blocks.end() ||
      Definition.OperationIndex >= Block->Ops.size())
    return std::nullopt;
  const auto &Op = Block->Ops[Definition.OperationIndex];
  if (Op.Addr != Definition.Instruction || Op.Seq != Definition.Sequence ||
      Op.Output != Definition.Output || Definition.Instruction < 4)
    return std::nullopt;
  const auto Bytes =
      readImmutableCodeBytes(Image, Definition.Instruction - 4, 8);
  if (!Bytes)
    return std::nullopt;
  const auto Previous = llvm::support::endian::read32le(Bytes->data());
  const auto Word = llvm::support::endian::read32le(Bytes->data() + 4);
  const unsigned BaseRegister = (Word >> 5) & 31;
  const auto Page = adrp(Previous, Definition.Instruction - 4, BaseRegister);
  if (!Page || BaseRegister == 31)
    return std::nullopt;
  if ((Word & 0xff800000) == 0x91000000 && Op.Opcode == NdOp::INT_ADD &&
      Op.Output == NdVar::reg((Word & 31) * 8, 8)) {
    const uint64_t Delta = uint64_t((Word >> 10) & 4095)
                           << ((Word & (1u << 22)) ? 12 : 0);
    const auto Value = addSigned(*Page, int64_t(Delta));
    return Value ? std::optional<FrameHeaderWord>(
                       {*Value, FrameHeaderWord::Kind::Address})
                 : std::nullopt;
  }
  const auto LoadKind = Word & 0xffc00000;
  if ((LoadKind == 0xf9400000 || LoadKind == 0xfd400000) &&
      Op.Opcode == NdOp::LOAD && Op.Output.Size == 8) {
    const auto Slot = addSigned(*Page, ((Word >> 10) & 4095) * 8);
    return Slot ? std::optional<FrameHeaderWord>(
                      {*Slot, FrameHeaderWord::Kind::Load})
                : std::nullopt;
  }
  return std::nullopt;
}

std::optional<SourceFrameEffects>
nonEscapingBlockFrameEffects(const BinaryImage &Image, const LowFunc &Function,
                             const NativeSourceCalls &Calls,
                             const SourceCallOccurrenceKey &Site,
                             const SourceCallTypeHint &Binding) {
  if (Binding.CallKind != SourceCallTypeHint::Kind::ObjCMessage ||
      Binding.WeakImport || Binding.DoesNotReturn || !Binding.Receiver)
    return std::nullopt;
  SourceFrameEffects Effects;
  for (size_t Parameter = 0; Parameter < Binding.Signature.Parameters.size();
       ++Parameter) {
    const auto Consumer =
        objcNonEscapingBlockSignature(Image, Binding, unsigned(Parameter));
    if (!Consumer)
      continue;
    const auto Header = sourceFrameCallArgumentStorage(
        Function, Image.Arch, Calls, Site, Parameter, 32);
    if (!Header)
      continue;
    const auto Isa = frameHeaderWord(Image, Function, *Header, 0);
    const auto Flags = frameHeaderWord(Image, Function, *Header, 8);
    const auto Invoke = frameHeaderWord(Image, Function, *Header, 16);
    const auto Descriptor = frameHeaderWord(Image, Function, *Header, 24);
    if (!Isa || Isa->TheKind != FrameHeaderWord::Kind::Load || !Flags ||
        Flags->TheKind == FrameHeaderWord::Kind::Address || !Invoke ||
        Invoke->TheKind != FrameHeaderWord::Kind::Address || !Descriptor ||
        Descriptor->TheKind != FrameHeaderWord::Kind::Address ||
        !Image.hasAuthenticatedFunctionEntryAt(Invoke->Bits))
      continue;
    const auto RuntimeIsa = darwinRuntimeGlobalAddressHint(Image, Isa->Bits);
    if (!RuntimeIsa || RuntimeIsa->TargetName != "_NSConcreteStackBlock" ||
        !isImmutableImageImportSlot(Image, Isa->Bits))
      continue;
    uint64_t FlagBits = Flags->Bits;
    if (Flags->TheKind == FrameHeaderWord::Kind::Load) {
      const auto Bytes = readImmutableImageBytes(Image, Flags->Bits, 8);
      if (!Bytes)
        continue;
      FlagBits = llvm::support::endian::read64le(Bytes->data());
    }
    if (FlagBits > UINT32_MAX ||
        ((FlagBits & (1u << 28)) && !(FlagBits & (1u << 23))))
      continue;
    std::string Error;
    const auto D = readObjCBlockDescriptor(Image, Descriptor->Bits,
                                           uint32_t(FlagBits), Error);
    if (!D || D->LiteralSize < 32 ||
        D->LiteralSize >
            ::neverd::limits::loader::
                kObjCCallHintsNonEscapingBlockFrameEffectsDLiteralSizeLimit ||
        !D->Limitations.empty() || !D->InvokeTypeHint ||
        !equalSourceABIs(*D->InvokeTypeHint, *Consumer))
      continue;
    const auto Storage = sourceFrameCallArgumentStorage(
        Function, Image.Arch, Calls, Site, Parameter, D->LiteralSize);
    if (!Storage || Storage->FrameOffset != Header->FrameOffset ||
        !std::equal(Header->Bytes.begin(), Header->Bytes.end(),
                    Storage->Bytes.begin()))
      continue;
    bool OwnershipInitialized = true;
    for (const auto &Capture : D->Captures) {
      if (Capture.StorageKind == ObjCBlockCaptureRange::Kind::NonObjectBytes)
        continue;
      if (Capture.StorageKind == ObjCBlockCaptureRange::Kind::Unknown ||
          Capture.Offset > D->LiteralSize ||
          Capture.Size > D->LiteralSize - Capture.Offset) {
        OwnershipInitialized = false;
        break;
      }
      for (uint64_t I = 0; I < Capture.Size; ++I)
        OwnershipInitialized &= Storage->Bytes[Capture.Offset + I].Initialized;
    }
    if (OwnershipInitialized)
      Effects.WritableFrameParameters.emplace(Parameter, D->LiteralSize);
  }
  return !Effects.empty() &&
                 sourceFrameEffectsMatchABI(Effects, Binding.Signature)
             ? std::optional(Effects)
             : std::nullopt;
}

bool hasNonEscapingBlockParameter(const BinaryImage &Image,
                                  const SourceCallTypeHint &Binding) {
  if (Binding.CallKind != SourceCallTypeHint::Kind::ObjCMessage ||
      !Binding.Receiver || Binding.WeakImport || Binding.DoesNotReturn)
    return false;
  for (size_t I = 0; I < Binding.Signature.Parameters.size(); ++I)
    if (objcNonEscapingBlockSignature(Image, Binding, unsigned(I)))
      return true;
  return false;
}

std::map<SourceCallOccurrenceKey, SourceFrameEffects>
addNonEscapingBlockFrameEffects(
    const BinaryImage &Image, const LowFunc &Function,
    const std::map<va_t, SourceCallTypeHint> &Candidates,
    NativeSourceCalls &Calls) {
  auto Working = Calls;
  std::map<SourceCallOccurrenceKey, SourceFrameEffects> Proven;
  // Dependencies may use only completed proof rounds. A cycle cannot create
  // its own lifetime permission, and candidate ordering cannot supply proof.
  for (unsigned Round = 0;
       Round < ::neverd::limits::loader::
                   kObjCCallHintsAddNonEscapingBlockFrameEffectsRoundLimit;
       ++Round) {
    std::map<SourceCallOccurrenceKey, SourceFrameEffects> Next;
    for (const auto &[Site, Contract] : Working) {
      if (Proven.count(Site))
        continue;
      const auto Binding = Candidates.find(Site.Instruction);
      if (Binding == Candidates.end() ||
          !hasNonEscapingBlockParameter(Image, Binding->second))
        continue;
      if (const auto Effect = nonEscapingBlockFrameEffects(
              Image, Function, Working, Site, Binding->second))
        Next.emplace(Site, *Effect);
      if (Proven.size() + Next.size() > 8)
        return {};
    }
    if (Next.empty())
      break;
    for (const auto &[Site, Effect] : Next) {
      static_cast<SourceFrameEffects &>(Working.at(Site)) = Effect;
      Proven.emplace(Site, Effect);
    }
  }
  Calls = std::move(Working);
  return Proven;
}
} // namespace

std::optional<SourceFrameEffects> objcNonEscapingBlockSourceFrameEffects(
    const BinaryImage &Image, const LowFunc &Function,
    const SourceCallOccurrenceKey &Site, const SourceCallTypeHint &Binding,
    const std::map<va_t, SourceFunctionTypeHint> *NativeCallees) {
  if (Image.Arch != Arch::AArch64 ||
      !hasNonEscapingBlockParameter(Image, Binding))
    return std::nullopt;
  const auto Candidates =
      sourceCallCandidates(Image, Function, nullptr, nullptr);
  const auto Current = Candidates.find(Site.Instruction);
  if (Current == Candidates.end() || !Site.StaticTarget ||
      Binding.TargetAddress != *Site.StaticTarget ||
      Current->second.TargetAddress != Binding.TargetAddress ||
      Current->second.TargetName != Binding.TargetName ||
      Current->second.CallKind != Binding.CallKind ||
      Current->second.OwnerClass != Binding.OwnerClass ||
      Current->second.Selector != Binding.Selector ||
      Current->second.SelectorReferenceAddress !=
          Binding.SelectorReferenceAddress ||
      Current->second.Receiver != Binding.Receiver ||
      !equalSourceABIs(Current->second.Signature, Binding.Signature))
    return std::nullopt;
  size_t Budget = ::neverd::limits::loader::
      kObjCCallHintsObjcNonEscapingBlockSourceFrameEffectsBudget;
  if (!immutableNativeFrameMachineMatches(Image, Function, Budget))
    return std::nullopt;
  auto Calls =
      objcFrameCallContracts(Image, Function, Candidates, NativeCallees);
  if (!Calls || !Calls->count(Site))
    return std::nullopt;
  const auto Effects =
      addNonEscapingBlockFrameEffects(Image, Function, Candidates, *Calls);
  const auto Found = Effects.find(Site);
  return Found == Effects.end() ? std::nullopt : std::optional(Found->second);
}

std::map<va_t, SourceCallTypeHint> buildObjCSourceCallHints(
    const BinaryImage &Image, const LowFunc &Function,
    const std::map<unsigned, ObjCReceiverTypeHint> *BlockParameters,
    const std::map<uint64_t, ObjCReceiverTypeHint> *BlockCaptures,
    const std::map<va_t, SourceFunctionTypeHint> *NativeCallees) {
  auto Candidates =
      sourceCallCandidates(Image, Function, BlockParameters, BlockCaptures);
  std::map<va_t, SourceCallTypeHint> Result;
  bool NeedsCopies = false;
  for (const auto &[Address, Hint] : Candidates)
    if (hasIndirectSourceParameters(Hint.Signature))
      NeedsCopies = true;
    else
      Result.emplace(Address, Hint);
  if (!NeedsCopies || Image.Arch != Arch::AArch64)
    return Result;
  auto Entry = swiftMangledReceiverClassMethodSourceABI(Image, Function.Entry);
  if (!Entry)
    Entry = objcMethodSourceTypeHint(Image, Function.Entry);
  size_t Budget =
      ::neverd::limits::loader::kObjCCallHintsBuildObjCSourceCallHintsBudget;
  if (!Entry || !immutableNativeFrameMachineMatches(Image, Function, Budget))
    return Result;
  // Stable declarations own the ABI; the shared byte query separately
  // certifies each current block borrow before by-value copies can use it.
  auto Contracts =
      objcFrameCallContracts(Image, Function, Candidates, NativeCallees);
  if (!Contracts)
    return Result;
  auto &Calls = *Contracts;
  addNonEscapingBlockFrameEffects(Image, Function, Candidates, Calls);
  for (auto &[Address, Hint] : Candidates) {
    if (!hasIndirectSourceParameters(Hint.Signature))
      continue;
    std::optional<SourceCallOccurrenceKey> Site = Hint.NativeSwiftReceiver;
    if (!Site)
      for (const auto &[Key, Contract] : Calls)
        if (Key.Instruction == Address)
          Site = Key;
    if (!Site)
      continue;
    const auto Copies =
        sourceFrameByValueCopies(Function, Image.Arch, Calls, *Site, *Entry);
    if (!Copies || Copies->size() != 1 || Copies->front().Parameter != 2)
      continue;
    const auto &Copy = Copies->front();
    Hint.ByValueCopy = SourceCallTypeHint::ByValueCopyStorage{
        Function.Entry, *Site, 2, Copy.FrameOffset,
        static_cast<uint32_t>(Copy.Bytes)};
    if (isObjCByValueCopyHint(Hint, Function.Entry, Image.Arch))
      Result.emplace(Address, std::move(Hint));
  }
  return Result;
}
} // namespace neverd

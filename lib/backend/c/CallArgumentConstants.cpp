//===- CallArgumentConstants.cpp - Named C argument values -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Select a named value only in its declared enumeration or a documented
/// system parameter. Keep the original integer for unrecognised choices.
///
//===----------------------------------------------------------------------===//

#include "CallArgumentConstants.h"

#include "CIdentifier.h"
#include "WindowsTag.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/ImportCallee.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <array>
#include <initializer_list>

namespace neverd::c_detail {

std::optional<std::string> enumeratorName(const NdType &Type, uint64_t Value) {
  if (!Type.IsEnum ||
      Type.FieldDisplayOffsets.size() != Type.FieldDisplayNames.size())
    return std::nullopt;
  for (size_t I = 0; I < Type.FieldDisplayOffsets.size(); ++I) {
    if (Type.FieldDisplayOffsets[I] != Value)
      continue;
    const auto &Name = Type.FieldDisplayNames[I];
    if (!Name.empty() && canonicalizeCProjectionIdentifier(Name, "") == Name)
      return Name;
  }
  return std::nullopt;
}

static llvm::ArrayRef<WindowsArgument> publicArguments(llvm::StringRef Name) {
  using enum WindowsArgument;
  struct Routine {
    llvm::StringLiteral Name;
    std::initializer_list<WindowsArgument> Parameters;
  };
  // Never infer a role from a suffix or a parameter named "Flags".
  // Raw WDF dispatches with a hidden globals argument do not match.
  static constexpr Routine Routines[] = {
      {"ExAllocatePool", {Pool, Raw}},
      {"ExAllocatePoolWithQuota", {QuotaPool, Raw}},
      {"ExAllocateCacheAwareRundownProtection", {Pool, Tag}},
      {"FsRtlAllocatePool", {Pool, Raw}},
      {"FsRtlAllocatePoolWithQuota", {QuotaPool, Raw}},
      {"ExAllocatePoolWithTag", {Pool, Raw, Tag}},
      {"ExAllocatePoolWithQuotaTag", {QuotaPool, Raw, Tag}},
      {"ExAllocatePoolWithTagPriority", {Pool, Raw, Tag, Priority}},
      {"ExAllocatePool2", {PoolFlags, Raw, Tag}},
      {"ExAllocatePool3", {PoolFlags, Raw, Tag, Raw, Raw}},
      {"ExAllocatePoolZero", {Pool, Raw, Tag}},
      {"ExAllocatePoolUninitialized", {Pool, Raw, Tag}},
      {"ExAllocatePoolQuotaZero", {QuotaPool, Raw, Tag}},
      {"ExAllocatePoolQuotaUninitialized", {QuotaPool, Raw, Tag}},
      {"ExAllocatePoolPriorityZero", {Pool, Raw, Tag, Priority}},
      {"ExAllocatePoolPriorityUninitialized", {Pool, Raw, Tag, Priority}},
      {"FsRtlAllocatePoolWithTag", {Pool, Raw, Tag}},
      {"FsRtlAllocatePoolWithQuotaTag", {QuotaPool, Raw, Tag}},
      {"FsRtlAllocateAePushLock", {Pool, Tag}},
      {"_RxAllocatePoolWithTag", {Raw, Raw, Tag, Raw, Raw}},
      {"ExFreePoolWithTag", {Raw, Tag}},
      {"ExFreePool2", {Raw, Tag, Raw, Raw}},
      {"ExInitializeNPagedLookasideList", {Raw, Raw, Raw, Raw, Raw, Tag, Raw}},
      {"ExInitializePagedLookasideList", {Raw, Raw, Raw, Raw, Raw, Tag, Raw}},
      {"ExInitializeLookasideListEx",
       {Raw, Raw, Raw, Pool, Raw, Raw, Tag, Raw}},
      // Object reference tracing. The Ob macros call the Obf exports.
      {"ObReferenceObjectWithTag", {Raw, Tag}},
      {"ObDereferenceObjectWithTag", {Raw, Tag}},
      {"ObfReferenceObjectWithTag", {Raw, Tag}},
      {"ObfDereferenceObjectWithTag", {Raw, Tag}},
      {"ObDereferenceObjectDeferDeleteWithTag", {Raw, Tag}},
      {"ObReferenceObjectByHandleWithTag", {Raw, Raw, Raw, Raw, Tag, Raw, Raw}},
      {"ObReferenceObjectByPointerWithTag", {Raw, Raw, Raw, Raw, Tag}},
      // Filter manager, NDIS, storage and video ports, and WDF.
      {"FltAllocatePoolAlignedWithTag", {Raw, Pool, Raw, Tag}},
      {"FltFreePoolAlignedWithTag", {Raw, Raw, Tag}},
      {"NdisAllocateMemoryWithTag", {Raw, Raw, Tag}},
      {"NdisAllocateMemoryWithTagPriority", {Raw, Raw, Tag, Priority}},
      {"NdisFreeMemoryWithTagPriority", {Raw, Raw, Tag}},
      {"NdisAllocateGenericObject", {Raw, Tag, Raw}},
      {"StorPortAllocatePool", {Raw, Raw, Tag, Raw}},
      {"VideoPortAllocatePool", {Raw, Raw, Raw, Tag}},
      {"WdfMemoryCreate", {Raw, Pool, Tag, Raw, Raw, Raw}},
      {"WdfLookasideListCreate", {Raw, Raw, Pool, Raw, Tag, Raw}},
      // Allocation and protection are separate domains even at the same call.
      {"ZwAllocateVirtualMemory", {Raw, Raw, Raw, Raw, Allocation, Protection}},
      {"NtAllocateVirtualMemory", {Raw, Raw, Raw, Raw, Allocation, Protection}},
      {"ZwFreeVirtualMemory", {Raw, Raw, Raw, FreeType}},
      {"NtFreeVirtualMemory", {Raw, Raw, Raw, FreeType}},
      {"VirtualAlloc", {Raw, Raw, Allocation, Protection}},
      {"VirtualAllocEx", {Raw, Raw, Raw, Allocation, Protection}},
      {"VirtualFree", {Raw, Raw, FreeType}},
      {"VirtualFreeEx", {Raw, Raw, Raw, FreeType}},
      {"VirtualProtect", {Raw, Raw, Protection, Raw}},
      {"VirtualProtectEx", {Raw, Raw, Raw, Protection, Raw}},
      {"MmMapIoSpaceEx", {Raw, Raw, Protection}},
      {"MmProtectMdlSystemAddress", {Raw, Protection}},
  };
  // The common query is an unrelated call. Bucket by spelling length
  // at compile time, with no heap table or initialization on first use.
  static constexpr size_t Longest = [] {
    size_t N = 0;
    for (auto &R : Routines)
      N = std::max(N, R.Name.size());
    return N;
  }();
  static constexpr auto Index = [] {
    struct {
      std::array<unsigned, Longest + 1> Head{};
      std::array<unsigned, std::size(Routines)> Next{};
    } Result;
    for (unsigned I = 0; I < std::size(Routines); ++I) {
      auto &Head = Result.Head[Routines[I].Name.size()];
      Result.Next[I] = Head;
      Head = I + 1;
    }
    return Result;
  }();
  if (Name.size() <= Longest)
    for (unsigned N = Index.Head[Name.size()]; N; N = Index.Next[N - 1]) {
      const auto &R = Routines[N - 1];
      if (Name == R.Name)
        return {R.Parameters.begin(), R.Parameters.size()};
    }
  return {};
}

llvm::ArrayRef<WindowsArgument> windowsArguments(llvm::StringRef Name,
                                                 size_t Count) {
  auto Roles = publicArguments(Name);
  return Roles.size() == Count ? Roles : llvm::ArrayRef<WindowsArgument>{};
}

ArgumentDomain CallRoles::domain(unsigned I, const TypeRef &Parameter) const {
  if (Forwarded.empty())
    return ArgumentDomain::parameter(
        Public.empty() ? WindowsArgument::Raw : Public[I], Parameter);
  const auto &D = Forwarded[I];
  if (!Parameter)
    return D;
  if (Parameter->IsEnum)
    return ArgumentDomain::parameter(WindowsArgument::Raw, Parameter);
  return Parameter->Kind == NdTypeKind::Int && Parameter->Size == D.width()
             ? D
             : ArgumentDomain{};
}

void ArgumentTransfer::seed(llvm::StringRef Name, const FunctionSym *Function,
                            ParameterDomains &Domains) const {
  if (Function &&
      (isUserFunctionDeclaration(*Function) || !Function->PlatformConvention ||
       Function->IsVariadic ||
       (!Function->Params.empty() && Function->Params.size() != Inputs.size())))
    return;
  const auto Roles = windowsArguments(Name, Inputs.size());
  if (Roles.empty() && (!Function || Function->Params.empty()))
    return;
  for (unsigned I = 0; I < Inputs.size(); ++I) {
    auto Type = Function && !Function->Params.empty()
                    ? Function->Params[I].second
                    : nullptr;
    Domains.push_back(ArgumentDomain::parameter(
        Roles.empty() ? WindowsArgument::Raw : Roles[I], Type));
  }
}

void ArgumentTransfer::project(llvm::ArrayRef<ArgumentDomain> Inner,
                               ParameterDomains &Outer) const {
  if (Inputs.size() != Inner.size())
    return;
  Outer.resize(Parameters);
  llvm::SmallVector<bool, 4> Seen(Parameters);
  for (unsigned I = 0; I < Inputs.size(); ++I) {
    const auto [Index, Bytes] = Inputs[I];
    if (!Bytes)
      continue;
    const auto &D = Inner[I];
    // A second use as a size, tag or incompatible domain is a veto.
    if (Bytes < D.width() || (Seen[Index] && Outer[Index] != D))
      Outer[Index] = {};
    else
      Outer[Index] = D;
    Seen[Index] = true;
  }
  if (llvm::none_of(Outer, [](const auto &D) { return bool(D); }))
    Outer.clear();
}

CallRoles externalArguments(llvm::StringRef Name, va_t Entry, size_t Count,
                            WrapperDomains<va_t> &Omitted,
                            const CEmitterOptions &Options,
                            const BinaryImage *Image,
                            const DebugContext *Debug) {
  if (!Options.ArgumentTransfers || !Entry || !Image ||
      !Options.ArgumentTransfers->contains(Entry))
    return {windowsArguments(Name, Count), {}};
  auto Domains = Omitted.resolve(
      Entry,
      [&](va_t At, ArgumentTransfer &Step, ParameterDomains &Seed) -> va_t {
        const auto It = Options.ArgumentTransfers->find(At);
        if (It == Options.ArgumentTransfers->end())
          return 0;
        const auto &T = It->second;
        if (Debug)
          if (auto FS = Debug->resolveFunction(At);
              FS && (isUserFunctionDeclaration(*FS) || FS->IsVariadic ||
                     !FS->PlatformConvention))
            return 0;
        Step.Parameters = T.Arguments.size();
        for (auto A : T.Arguments)
          Step.Inputs.push_back({A.Index, A.Bytes});
        if (!T.ThroughSlot && Options.ArgumentTransfers->contains(T.Target))
          return T.Target;
        // Only a real import is authoritative outside the emitted unit.
        const auto Import = importCalleeCName(*Image, T.Target);
        auto Roles = publicArguments(Import);
        if (Roles.empty() || Roles.size() > Step.Inputs.size())
          return 0;
        std::optional<FunctionSym> FS;
        if (Debug) {
          // An omitted IAT call needs the validated ABI and declaration
          // origin, not the C spelling of every type in the header library.
          FS = Debug->resolvePrototypeABI(Import);
          if (FS && isUserFunctionDeclaration(*FS))
            return 0;
          if (!T.ThroughSlot || !FS ||
              Debug->hasAuthenticatedFunctionSignatures() ||
              llvm::binary_search(Debug->boundFunctionEntries(), T.Target)) {
            FS = Debug->resolveFunction(T.Target);
          } else if (Options.UserNameReads) {
            // An address declaration added later must invalidate this view.
            Options.UserNameReads->note(T.Target);
          }
        }
        Step.Inputs.resize(Roles.size());
        Step.seed(Import, FS ? &*FS : nullptr, Seed);
        // The omitted import's enum declaration need not be part of this C
        // unit. Use only known system roles, with scoped numeric definitions.
        for (auto &D : Seed)
          D.Enum.reset();
        return 0;
      });
  if (Domains.size() < Count)
    return {};
  return {{}, Domains.take_front(Count)};
}

namespace {
struct Symbol {
  uint64_t Value;
  llvm::StringLiteral Name;
};

// wdm.h: POOL_TYPE and EX_POOL_PRIORITY are choices, not sets of flags.
// These names are fallbacks for imports without a recovered enum definition.
constexpr Symbol PoolTypes[] = {{0, "NonPagedPool"},
                                {1, "PagedPool"},
                                {4, "NonPagedPoolCacheAligned"},
                                {5, "PagedPoolCacheAligned"},
                                {0x20, "NonPagedPoolSession"},
                                {0x21, "PagedPoolSession"},
                                {0x200, "NonPagedPoolNx"},
                                {0x204, "NonPagedPoolNxCacheAligned"},
                                {0x220, "NonPagedPoolSessionNx"}};
constexpr Symbol Priorities[] = {{0, "LowPoolPriority"},
                                 {8, "LowPoolPrioritySpecialPoolOverrun"},
                                 {9, "LowPoolPrioritySpecialPoolUnderrun"},
                                 {16, "NormalPoolPriority"},
                                 {24, "NormalPoolPrioritySpecialPoolOverrun"},
                                 {25, "NormalPoolPrioritySpecialPoolUnderrun"},
                                 {32, "HighPoolPriority"},
                                 {40, "HighPoolPrioritySpecialPoolOverrun"},
                                 {41, "HighPoolPrioritySpecialPoolUnderrun"}};
constexpr Symbol PoolModifiers[] = {{0x10, "POOL_RAISE_IF_ALLOCATION_FAILURE"},
                                    {0x100, "POOL_COLD_ALLOCATION"}};
constexpr Symbol QuotaModifiers[] = {{8, "POOL_QUOTA_FAIL_INSTEAD_OF_RAISE"},
                                     {0x100, "POOL_COLD_ALLOCATION"}};
// POOL_FLAGS is a 64-bit integer, not POOL_TYPE. Do not name range
// delimiters, reserved bits or aliases of the same bit.
constexpr Symbol PoolBits[] = {{0x40, "POOL_FLAG_NON_PAGED"},
                               {0x80, "POOL_FLAG_NON_PAGED_EXECUTE"},
                               {0x100, "POOL_FLAG_PAGED"},
                               {1, "POOL_FLAG_USE_QUOTA"},
                               {2, "POOL_FLAG_UNINITIALIZED"},
                               {4, "POOL_FLAG_SESSION"},
                               {8, "POOL_FLAG_CACHE_ALIGNED"},
                               {0x20, "POOL_FLAG_RAISE_ON_FAILURE"},
                               {0x100000000ULL, "POOL_FLAG_SPECIAL_POOL"}};
// winnt.h: page access occupies one choice; modifiers are independent.
constexpr Symbol PageAccess[] = {{1, "PAGE_NOACCESS"},
                                 {2, "PAGE_READONLY"},
                                 {4, "PAGE_READWRITE"},
                                 {8, "PAGE_WRITECOPY"},
                                 {0x10, "PAGE_EXECUTE"},
                                 {0x20, "PAGE_EXECUTE_READ"},
                                 {0x40, "PAGE_EXECUTE_READWRITE"},
                                 {0x80, "PAGE_EXECUTE_WRITECOPY"}};
constexpr Symbol PageModifiers[] = {{0x100, "PAGE_GUARD"},
                                    {0x200, "PAGE_NOCACHE"},
                                    {0x400, "PAGE_WRITECOMBINE"}};
constexpr Symbol Allocations[] = {
    {0x1000, "MEM_COMMIT"},        {0x2000, "MEM_RESERVE"},
    {0x80000, "MEM_RESET"},        {0x100000, "MEM_TOP_DOWN"},
    {0x200000, "MEM_WRITE_WATCH"}, {0x400000, "MEM_PHYSICAL"},
    {0x1000000, "MEM_RESET_UNDO"}, {0x20000000, "MEM_LARGE_PAGES"}};
constexpr Symbol Frees[] = {{0x4000, "MEM_DECOMMIT"}, {0x8000, "MEM_RELEASE"}};
} // namespace

unsigned ArgumentDomain::width() const {
  return Enum ? Enum->Size : Role == WindowsArgument::PoolFlags ? 8 : 4;
}

bool ArgumentDomain::isMask() const {
  using enum WindowsArgument;
  return Role == PoolFlags || Role == Allocation || Role == Protection ||
         Role == Pool || Role == QuotaPool;
}

ArgumentDomain ArgumentDomain::parameter(WindowsArgument Role,
                                         const TypeRef &Type) {
  using enum WindowsArgument;
  if (Role == Tag)
    return {};
  if (Type && Type->IsEnum) {
    // An unrelated named enumeration on a matching import is a choice,
    // never a licence to combine that import's bits.
    if ((Role != Pool && Role != QuotaPool) || Type->Size != 4 ||
        (Type->SourceName != "_POOL_TYPE" && Type->SourceName != "POOL_TYPE"))
      Role = Raw;
    return {Role, Type};
  }
  ArgumentDomain D{Role, nullptr};
  if (Type && (Type->Kind != NdTypeKind::Int || Type->Size != D.width()))
    return {};
  return D;
}

void WindowsConstants::omitDefinitionsFrom(const WindowsConstants &Outer) {
  std::erase_if(Definitions, [&](const auto &Entry) {
    return Outer.Definitions.contains(Entry.first);
  });
}

std::string WindowsConstants::argument(CallRoles Roles, unsigned I,
                                       uint64_t Bits, unsigned Bytes,
                                       const TypeRef &Parameter) {
  if (!Roles.Forwarded.empty())
    return constant(Roles.domain(I, Parameter), Bits, Bytes);
  const auto Role = Roles.Public[I];
  using enum WindowsArgument;
  const unsigned Width = Role == PoolFlags ? 8 : 4;
  if (Role == Raw || Bytes < Width || (Width == 4 && Bits > UINT32_MAX))
    return {};
  if (Parameter && (Parameter->Size != Width ||
                    (Parameter->Kind != NdTypeKind::Int && !Parameter->IsEnum)))
    return {};
  if (Role == Tag && !(Parameter && Parameter->IsEnum)) {
    auto Text = windowsTagLiteral(Bits);
    UsesTags |= !Text.empty();
    return Text;
  }
  if (Role == Tag)
    return enumeratorName(*Parameter, Bits).value_or("");
  return constant(ArgumentDomain::parameter(Role, Parameter), Bits, Bytes);
}

std::string WindowsConstants::constant(ArgumentDomain Domain, uint64_t Bits,
                                       unsigned Bytes, ConstantUse Use) {
  using enum WindowsArgument;
  const auto Role = Domain.Role;
  const auto &Parameter = Domain.Enum;
  const unsigned Width = Domain.width();
  const bool Low = Use == ConstantUse::LowMask;
  const bool Operand =
      Use == ConstantUse::BitOperand || Use == ConstantUse::AndOperand || Low;
  if (!Domain || (Operand && !Domain.isMask()))
    return {};
  if (Low) {
    if (!Bytes || Bytes >= 8 || Bits >> (Bytes * 8))
      return {};
  } else if (Bytes < Width) {
    return {};
  }
  if (Parameter && !Operand)
    if (auto Name = enumeratorName(*Parameter, Bits))
      return *Name;
  if (Role == Raw)
    return {};
  llvm::ArrayRef<Symbol> Choices, Flags;
  uint64_t Base = 0;
  switch (Role) {
  case Pool:
  case QuotaPool:
    Choices = PoolTypes;
    Flags = Role == Pool ? llvm::ArrayRef(PoolModifiers)
                         : llvm::ArrayRef(QuotaModifiers);
    Base = Bits;
    for (auto F : Flags)
      Base &= ~F.Value;
    break;
  case Priority:
    Choices = Priorities;
    Base = Bits;
    break;
  case PoolFlags:
    Flags = PoolBits;
    break;
  case Allocation:
    Flags = Allocations;
    break;
  case FreeType:
    Choices = Frees;
    Base = Bits;
    break;
  case Protection:
    Choices = PageAccess;
    Flags = PageModifiers;
    Base = Bits & 0xff;
    break;
  default:
    return {};
  }
  // AND often clears a small set of flags. Spell the complement only
  // when every cleared bit is named and ~ has the operation's width.
  bool Inverted = false;
  if (Use == ConstantUse::AndOperand && Bytes == Width) {
    const uint64_t Clear = Bits ^ (Width == 8 ? UINT64_MAX : UINT32_MAX);
    if (Clear && Clear < Bits) {
      uint64_t Unknown = Clear;
      for (auto Flag : Flags)
        Unknown &= ~Flag.Value;
      if (Unknown)
        return {};
      Bits = Clear;
      Base = 0;
      Inverted = true;
    }
  }
  if (Width == 4 && Bits > UINT32_MAX)
    return {};
  const auto Literal = [&](uint64_t Number) {
    return "0x" + llvm::utohexstr(Number) + (Width == 8 ? "ULL" : "U");
  };
  std::string Text;
  const auto Append = [&](Symbol S) {
    auto [It, Added] = Definitions.try_emplace(S.Name);
    if (Added)
      It->second = Literal(S.Value);
    if (!Text.empty())
      Text += " | ";
    Text += S.Name;
  };
  // A modifier by itself is not a complete choice: in x | 0x100,
  // 0x100 may be PAGE_GUARD or POOL_COLD_ALLOCATION, not NonPagedPool.
  const bool ModifierOnly =
      !Base &&
      (Operand || (Use == ConstantUse::Assignment && Role == Protection));
  if (!Choices.empty() && !ModifierOnly) {
    if (Parameter) {
      if (auto Name = enumeratorName(*Parameter, Base))
        Text = *Name;
    } else {
      for (auto Choice : Choices)
        if (Choice.Value == Base) {
          Append(Choice);
          break;
        }
    }
    if (Text.empty())
      return {};
    Bits &= ~Base;
  }
  for (auto Flag : Flags)
    if (Bits & Flag.Value) {
      Append(Flag);
      Bits &= ~Flag.Value;
    }
  if (!Text.empty() && Bits)
    Text += " | " + Literal(Bits);
  if ((Operand || Use == ConstantUse::Test) &&
      Text.find(" | ") != std::string::npos)
    Text = "(" + Text + ")";
  return Inverted ? "~" + Text : Text;
}

void WindowsConstants::writeBegin(llvm::raw_ostream &OS) const {
  for (const auto &[Name, Value] : Definitions)
    OS << "#pragma push_macro(\"" << Name << "\")\n#undef " << Name
       << "\n#define " << Name << " " << Value << "\n";
  if (UsesTags)
    OS << WindowsTagBegin;
}

void WindowsConstants::writeEnd(llvm::raw_ostream &OS) const {
  if (UsesTags)
    OS << WindowsTagEnd;
  for (const auto &Entry : Definitions)
    OS << "#pragma pop_macro(\"" << Entry.first << "\")\n";
}

} // namespace neverd::c_detail

//===- DebugParamBinding.cpp - Debug parameters by location ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DebugParamBinding.h"

#include "CIdentifier.h"

#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedCallConvention.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Twine.h"

#include <algorithm>
#include <set>

using namespace neverd;

bool neverd::reserveParameterTypeNames(CProjectionIdentifierAllocator &Names,
                                       const TypeRef &Type) {
  bool Reserved = false;
  auto Hold = [&](llvm::StringRef Name) {
    if (!Name.empty() && !Name.contains(' ') && !Names.holds(Name)) {
      Names.allocateVerbatim(Name);
      Reserved = true;
    }
  };
  for (const TypeRef *Part = &Type; *Part;) {
    const NdType &T = **Part;
    if (!T.TypedefName.empty())
      Hold(cNamedTypeSpelling(T.TypedefName));
    if (T.Kind == NdTypeKind::Ptr)
      Part = &T.Pointee;
    else if (T.Kind == NdTypeKind::Array)
      Part = &T.ElemType;
    else {
      // A tag (struct stat) is not a typedef. Use the unit's spelling.
      if (T.Kind == NdTypeKind::Struct && !T.SourceName.empty() &&
          T.Passing != NdRecordPassing::Complex)
        Hold(typeToC(*Part));
      break;
    }
  }
  return Reserved;
}

bool neverd::reserveParameterTypeNames(CProjectionIdentifierAllocator &Names,
                                       const FunctionSym &Signature) {
  bool Reserved = reserveParameterTypeNames(Names, Signature.ReturnType);
  for (const auto &Param : Signature.Params)
    Reserved |= reserveParameterTypeNames(Names, Param.second);
  return Reserved;
}

std::optional<int64_t>
neverd::stackParamOffset(Arch A, BinaryFormat F,
                         llvm::ArrayRef<RecoveredParamSite> Sites,
                         size_t Index) {
  const RecoveredParamSite &Site = Sites[Index];
  if (Site.RegOff != kNoParamReg || Site.MedIndex < 0)
    return std::nullopt;
  const auto Layout = getTargetRegInfo(A).integerArgumentLayout(F);
  if (!Layout.SlotBytes)
    return std::nullopt;
  // Stack arguments are numbered after every register position, or after the
  // registers the function uses where they follow those (i386 regparm): from
  // the lowest stack number, the first slot's.  A register parameter MedIR
  // promotes later, such as one a forwarder passes on, takes no number of
  // the stack's.
  int First = static_cast<int>(Layout.Registers.size());
  if (const CallArgumentConvention *Convention = callArgumentConvention(A, F);
      Convention && Convention->StackArgumentsFollowUsedRegisters) {
    First = Site.MedIndex;
    for (const RecoveredParamSite &Other : Sites)
      if (Other.RegOff == kNoParamReg && Other.MedIndex >= 0)
        First = std::min(First, Other.MedIndex);
  }
  if (Site.MedIndex < First)
    return std::nullopt;
  return Layout.EntryStackBase +
         static_cast<int64_t>(Site.MedIndex - First) * Layout.SlotBytes;
}

std::optional<DebugParamBindings> neverd::bindMsvcIndirectResultParams(
    Arch A, BinaryFormat F, const FunctionSym &Signature,
    llvm::ArrayRef<RecoveredParamSite> Sites, const DebugContext *Dbg) {
  const TypeRef Record =
      msvcIndirectReturnRecordType(Signature.ReturnType, A, F);
  if (!Record)
    return std::nullopt;
  const bool Member =
      !Signature.Params.empty() && Signature.Params[0].first == "this";
  const bool RegisterSized = Record->Size == 1 || Record->Size == 2 ||
                             Record->Size == 4 || Record->Size == 8;
  // A small record comes back so only where the source says it does.
  if (!Member &&
      (!Record->Size ||
       (RegisterSized && Record->Passing != NdRecordPassing::ByReference)))
    return std::nullopt;
  const int SretId = Member ? 1 : 0;
  FunctionSym Explicit = Signature;
  const TypeRef Pointer = NdType::makePtr(Record);
  Explicit.Params.insert(Explicit.Params.begin() + SretId, {"result", Pointer});
  Explicit.ReturnType = Pointer;
  const DebugParamBindings Bound =
      bindDebugParams(A, F, Explicit, Sites, Dbg, InstructionMode::Default);
  if (!Bound.Placed || llvm::none_of(Bound.Params, [&](const auto &B) {
        return B.Index == SretId;
      }))
    return std::nullopt;
  DebugParamBindings Result;
  Result.Placed = true;
  Result.Params.assign(Bound.Params.size(), {});
  std::set<std::pair<int, uint16_t>> Taken;
  for (size_t PI = 0; PI < Bound.Params.size(); ++PI) {
    DebugParamBinding B = Bound.Params[PI];
    if (B.Index < 0 || !Taken.insert({B.Index, B.Offset}).second)
      continue;
    if (B.Index == SretId) {
      Result.Params[PI].Result = true;
      continue;
    }
    if (B.Index > SretId)
      --B.Index;
    Result.Params[PI] = B;
  }
  return Result;
}

DebugParamBindings
neverd::bindDebugParams(Arch A, BinaryFormat F, const FunctionSym &Signature,
                        llvm::ArrayRef<RecoveredParamSite> Sites,
                        const DebugContext *Dbg, InstructionMode EntryMode) {
  DebugParamBindings Bindings;
  Bindings.Params.assign(Sites.size(), {});
  // A function of a language with conventions of its own has no rules that
  // say where its parameters arrive, but Go code compiled for Go's register
  // ABI, which has Go's (placeGoParameters).
  const bool Go = Signature.CallConv == DebugCallConv::GoRegisterABI;
  if (!Signature.PlatformConvention && !Go)
    return Bindings;
  std::vector<TypeRef> Types;
  for (const auto &[Name, Type] : Signature.Params) {
    (void)Name;
    if (Type && Dbg)
      Dbg->completeType(Type);
    Types.push_back(Type);
  }
  if (Signature.ReturnType && Dbg)
    Dbg->completeType(Signature.ReturnType);
  // fastcall and thiscall pass leading values in registers that the
  // ordinary i386 rules do not describe, and a function built without
  // lowering does not say where its parameters arrive.
  const bool OrdinaryConvention =
      A != Arch::X86 || Signature.CallConv == DebugCallConv::Unknown ||
      Signature.CallConv == DebugCallConv::Cdecl ||
      Signature.CallConv == DebugCallConv::Stdcall;
  // A function whose code reads no parameter has none to locate: what its
  // declaration takes goes unread.
  const bool Located =
      Sites.empty() || llvm::any_of(Sites, [](const RecoveredParamSite &Site) {
        return Site.RegOff != kNoParamReg || Site.MedIndex >= 0;
      });
  // Where the debug information says the parameters enter in registers, as
  // an i386 local function's do, they are there, whatever the convention.
  const auto Placement =
      !Located ? std::nullopt
      : Go     ? placeGoParameters(A, Types)
      : !Signature.ParamEntryLocations.empty()
          ? placeEnteredParameters(A, F, Signature.ReturnType, Types,
                                   Signature.ParamEntryLocations)
      : OrdinaryConvention
          ? placeSourceParameters(A, F, Signature.ReturnType, Types, false,
                                  std::nullopt, EntryMode)
          : std::nullopt;
  if (!Placement) {
    // A function that takes values in registers takes them in no order its
    // positions describe.
    if (!Signature.ParamEntryLocations.empty() || Go)
      return Bindings;
    // Without rules or locations, a debug parameter is the one at its
    // position only while each before it fills one integer slot, as in
    // every convention.
    const uint16_t Word = getTargetRegInfo(A).PointerSize;
    for (size_t PI = 0; PI < std::min(Sites.size(), Types.size()); ++PI) {
      const TypeRef &Type = Types[PI];
      if (!Type || Type->Size > Word ||
          !(Type->Kind == NdTypeKind::Int || Type->Kind == NdTypeKind::Ptr ||
            (Type->Kind == NdTypeKind::Struct && Type->IsEnum)))
        break;
      Bindings.Params[PI] = {static_cast<int>(PI), 0, true, false, false};
    }
    return Bindings;
  }
  Bindings.Placed = true;
  for (size_t PI = 0; PI < Sites.size(); ++PI) {
    const RecoveredParamSite &Site = Sites[PI];
    // A stack argument is numbered after the platform's registers, which are
    // not Go's: Go's stack pieces bind no recovered parameter.
    const std::optional<int64_t> Stack =
        Go ? std::nullopt : stackParamOffset(A, F, Sites, PI);
    auto At = [&](const SourceABIValueLocation &Where, int64_t &Delta) {
      Delta = 0;
      if (Where.Kind == SourceABICarrierKind::Stack) {
        if (!Stack || *Stack < Where.EntryStackOffset ||
            *Stack >=
                Where.EntryStackOffset + std::max<int64_t>(Where.ValueBytes, 1))
          return false;
        Delta = *Stack - Where.EntryStackOffset;
        return true;
      }
      return Site.RegOff != kNoParamReg && Where.RegisterOffset == Site.RegOff;
    };
    int64_t Delta = 0;
    if (Placement->ResultPointer && At(*Placement->ResultPointer, Delta)) {
      Bindings.Params[PI].Result = true;
      continue;
    }
    for (size_t DI = 0; DI < Placement->Parameters.size(); ++DI)
      for (const SourceParameterPiece &Piece : Placement->Parameters[DI]) {
        if (!At(Piece.Location, Delta))
          continue;
        const TypeRef &Declared = Types[DI];
        const uint16_t Size = Declared ? Declared->Size : 0;
        // A record is the location's value only where the source says the
        // call passes its bytes: a C++ class can arrive as the address of a
        // copy at the same place.
        const bool Bytes = !Declared || Declared->Kind != NdTypeKind::Struct ||
                           Declared->IsEnum ||
                           Declared->Passing == NdRecordPassing::ByValue;
        DebugParamBinding &B = Bindings.Params[PI];
        B.Index = static_cast<int>(DI);
        B.Offset = static_cast<uint16_t>(Piece.Offset + Delta);
        B.Bytes = Delta == 0 ? Piece.Location.ValueBytes : 0;
        B.Whole = Bytes && !Piece.Indirect && Piece.Offset == 0 && Delta == 0 &&
                  Piece.Location.ValueBytes >= Size &&
                  (Piece.Location.Kind != SourceABICarrierKind::Stack ||
                   Site.Bytes >= Size);
        // Scalar entry projection can rejoin a floating value split across
        // integer registers. Its full-width site anchors at the first physical
        // word, which is the high word on big-endian MIPS. A remaining site for
        // another piece means these are still separate machine parameters.
        const auto &Pieces = Placement->Parameters[DI];
        if (Declared && Declared->Kind == NdTypeKind::Float &&
            Site.Bytes == Size && Site.Bytes > Piece.Location.ValueBytes &&
            &Piece == &Pieces.front() &&
            llvm::all_of(Pieces, [&](const SourceParameterPiece &P) {
              return !P.Indirect &&
                     P.Location.Kind == SourceABICarrierKind::IntegerRegister &&
                     (&P == &Piece ||
                      llvm::none_of(
                          Sites, [&](const RecoveredParamSite &Other) {
                            return Other.RegOff == P.Location.RegisterOffset;
                          }));
            })) {
          B.Offset = 0;
          B.Whole = true;
        }
        B.Indirect = Piece.Indirect && Delta == 0;
        // Of the Microsoft C++ ABI's machines only i386 passes every class as
        // its bytes.
        B.Either = !Bytes && !Piece.Indirect && A != Arch::X86 &&
                   Declared->Passing == NdRecordPassing::Microsoft;
      }
  }
  return Bindings;
}

bool neverd::passesStatedArguments(const DebugContext *Dbg,
                                   const FunctionSym &Callee, size_t Passed) {
  if (!Dbg || !Callee.Addr)
    return false;
  const auto Stated = Dbg->resolveCallSignature(Callee.Addr);
  return Stated && !Stated->IsVariadic && Stated->Params.size() == Passed;
}

bool neverd::passesAddressOfCopy(Arch A, BinaryFormat F, const TypeRef &Type) {
  if (!Type || (Type->Kind != NdTypeKind::Struct &&
                Type->Size <= getTargetRegInfo(A).PointerSize))
    return false;
  const auto Placement = placeSourceParameters(A, F, NdType::makeVoid(), Type);
  return Placement && Placement->Parameters.size() == 1 &&
         Placement->Parameters.front().size() == 1 &&
         Placement->Parameters.front().front().Indirect;
}

TypeRef neverd::boundParamType(const FunctionSym &Signature,
                               const DebugParamBinding &Binding) {
  if (Binding.Index < 0 || (!Binding.Whole && !Binding.Indirect) ||
      static_cast<size_t>(Binding.Index) >= Signature.Params.size())
    return nullptr;
  const TypeRef &Type = Signature.Params[Binding.Index].second;
  return Type && Binding.Indirect ? NdType::makePtr(Type) : Type;
}

std::optional<DebugParamMember>
neverd::debugParamMember(const FunctionSym &Signature,
                         const DebugParamBinding &Binding,
                         const DebugContext *Dbg) {
  // The address of a record is none of its members.
  if (Binding.Indirect || Binding.Either || !Binding.Bytes ||
      Binding.Index < 0 ||
      static_cast<size_t>(Binding.Index) >= Signature.Params.size() || !Dbg)
    return std::nullopt;
  const TypeRef &Record = Signature.Params[Binding.Index].second;
  if (!Record || Record->Kind != NdTypeKind::Struct || Record->IsEnum ||
      (Binding.Whole && hasCValueLayout(Record)))
    return std::nullopt;
  Dbg->completeType(Record);
  const auto Path = Record->displayFieldPathAt(Binding.Offset, Binding.Bytes,
                                               /*EnterNestedAtZero=*/true,
                                               /*ArrayElements=*/false);
  const TypeRef Member = Record->displayFieldTypeAt(
      Binding.Offset, Binding.Bytes, /*ArrayElements=*/false);
  if (!Path || !Member || Member->Size != Binding.Bytes ||
      !llvm::all_of(*Path, [](char C) {
        return llvm::isAlnum(C) || C == '_' || C == '.';
      }))
    return std::nullopt;
  DebugParamMember Found{*Path, Member};
  std::replace(Found.Spelled.begin(), Found.Spelled.end(), '.', '_');
  return Found;
}

TypeRef neverd::heldParamType(const FunctionSym &Signature,
                              const DebugParamBinding &Binding,
                              const DebugContext *Dbg) {
  if (const auto Member = debugParamMember(Signature, Binding, Dbg))
    return Member->Type;
  return boundParamType(Signature, Binding);
}

std::string
neverd::debugPieceName(llvm::StringRef Name, const DebugParamBinding &Binding,
                       const std::optional<DebugParamMember> &Member) {
  // A piece of a record, such as a string's length in its second register,
  // is named after the value and the member it holds (`a_len`); a later
  // piece no one member is, after where it starts in the value (`p_8`).
  if (Name.empty())
    return {};
  if (Member)
    return (Name + "_" + Member->Spelled).str();
  return Binding.Whole || Binding.Offset == 0
             ? Name.str()
             : (Name + "_" + llvm::Twine(Binding.Offset)).str();
}

std::string neverd::debugParamName(const FunctionSym &Signature,
                                   const DebugParamBinding &Binding,
                                   const DebugContext *Dbg) {
  if (Binding.Result)
    return "result";
  if (Binding.Index < 0 ||
      static_cast<size_t>(Binding.Index) >= Signature.Params.size())
    return {};
  return debugPieceName(Signature.Params[Binding.Index].first, Binding,
                        debugParamMember(Signature, Binding, Dbg));
}

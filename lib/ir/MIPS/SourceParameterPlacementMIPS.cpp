//===- SourceParameterPlacementMIPS.cpp - MIPS scalar carriers -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// MIPS scalar and fixed natural-record transport.
/// ELF source admission authenticates the FP profile and callable contract.
//===----------------------------------------------------------------------===//

#include "../SourceParameterPlacementDetail.h"

#include "neverd/ArchSupport.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <utility>

using namespace neverd;
using namespace neverd::source_placement;

namespace {
struct ParameterCursor {
  const TargetRegInfo &TRI;
  IntegerArgumentLayout Layout;
  bool MIPS16;
  unsigned Next = 0;
  unsigned FloatingPrefix = 0;
  bool LeadingFloating;
  // EABI counts floating registers and stack words apart from the integer
  // registers.
  unsigned NextFloating = 0;
  unsigned StackWords = 0;

  // EABI, as GCC implements it for the R5900, whose floating registers hold
  // single precision values: a named float takes the next of f12-f19, any
  // other scalar the next of a0-a7 (t0-t3 by EABI's names), and either kind
  // takes the next stack word when its registers are used up.
  bool appendEABIScalar(const TypeRef &Type, bool Named,
                        std::vector<SourceParameterPiece> &Pieces) {
    const unsigned Slot = Layout.SlotBytes;
    const bool Floating = isFloatingScalar(Type);
    if ((!isIntegerScalar(Type) && !Floating) ||
        (Type->Size != 1 && Type->Size != 2 && Type->Size != 4 &&
         Type->Size != 8) ||
        Type->Size > Slot)
      return false;
    if (Floating && Type->Size == 4 && Named) {
      if (NextFloating < 8) {
        Pieces.push_back(registerPiece(SourceABICarrierKind::FloatingRegister,
                                       mipsreg::w(12 + NextFloating++), 0, 4));
        return true;
      }
    } else if (Next < Layout.Registers.size()) {
      Pieces.push_back(registerPiece(SourceABICarrierKind::IntegerRegister,
                                     Layout.Registers[Next++], 0,
                                     static_cast<uint16_t>(Type->Size)));
      return true;
    }
    // Each argument starts its stack word at its lowest address.
    Pieces.push_back(
        stackPiece(Layout.EntryStackBase + int64_t(StackWords++) * Slot, 0,
                   static_cast<uint16_t>(Type->Size)));
    return true;
  }

  bool appendScalar(const TypeRef &Type, bool Named,
                    std::vector<SourceParameterPiece> &Pieces) {
    if (isMIPSEABI(TRI.TheArch))
      return appendEABIScalar(Type, Named, Pieces);
    const unsigned Slot = Layout.SlotBytes;
    const bool Little = archLittleEndian(TRI.TheArch);
    const bool Floating = isFloatingScalar(Type);
    if (Floating && Type->Size != 4 && Type->Size != 8)
      return false;
    if ((!isIntegerScalar(Type) && !Floating) ||
        (Type->Size != 1 && Type->Size != 2 && Type->Size != 4 &&
         Type->Size != 8))
      return false;
    // o32 long long uses an even/odd register pair, or an 8-byte aligned
    // stack pair; it never straddles a3 and the first stack argument.
    if (Slot == 4)
      Next = mips::alignedO32ArgumentSlot(Next, Type);
    const unsigned Count = (Type->Size + Slot - 1) / Slot;
    // n32 and n64 share eight argument positions between a0-a7 and f12-f19.
    // o32 uses f12/f14 only for the first two leading FP arguments; their
    // word positions still consume the integer argument area.
    const bool InFPR =
        Floating && !MIPS16 &&
        (Slot == 8 ? Named && Next < 8 : LeadingFloating && FloatingPrefix < 2);
    LeadingFloating &= Floating;
    if (InFPR) {
      const unsigned Register =
          Slot == 8 ? 12 + Next : 12 + 2 * FloatingPrefix++;
      Pieces.push_back(registerPiece(SourceABICarrierKind::FloatingRegister,
                                     mipsreg::w(Register), 0, Type->Size));
      Next += Count;
      return true;
    }
    for (unsigned I = 0; I < Count; ++I, ++Next) {
      const auto Bytes =
          static_cast<uint16_t>(std::min<unsigned>(Type->Size, Slot));
      // Integer pieces use significance offsets, not host byte addresses.
      const auto Offset =
          static_cast<uint16_t>((Little ? I : Count - I - 1) * Slot);
      if (Next < Layout.Registers.size()) {
        Pieces.push_back(registerPiece(SourceABICarrierKind::IntegerRegister,
                                       Layout.Registers[Next], Offset, Bytes));
      } else {
        const int64_t Stack =
            Layout.EntryStackBase + (Next - Layout.Registers.size()) * Slot;
        // Big-endian integers are right-justified; floating values occupy
        // the lowest addressed bytes of the stack slot.
        Pieces.push_back(stackPiece(
            Stack + (Little || Floating ? 0 : Slot - Bytes), Offset, Bytes));
      }
    }
    return true;
  }
};

/// Layout has already validated the finite, acyclic member tree. Passing is
/// a separate language contract: a natural shape alone does not make a C++
/// class or a compiler register tuple a C by-value record.
bool hasCRecordMembers(const TypeRef &Type) {
  if (Type->Kind == NdTypeKind::Array)
    return hasCRecordMembers(Type->ElemType);
  if (Type->Kind != NdTypeKind::Struct)
    return !sourceAArch64VectorBytes(Type);
  return !Type->IsEnum && !Type->RegisterReturnRecord &&
         (!Type->IsUnion || !Type->SourceName.empty()) &&
         Type->Passing == NdRecordPassing::ByValue &&
         Type->FieldDisplayBits.empty() &&
         std::all_of(Type->Fields.begin(), Type->Fields.end(),
                     hasCRecordMembers);
}

bool completeRecord(const TypeRef &Type, const TargetRegInfo &TRI) {
  if (!isRecord(Type))
    return false;
  const auto Natural = NdType::makeStruct(Type->Fields, TRI.PointerSize);
  return Natural && Type->Size == Natural->Size &&
         Type->Alignment == Natural->Alignment &&
         Type->FieldOffsets == Natural->FieldOffsets && hasCRecordMembers(Type);
}

void setCarrierWidths(std::vector<SourceParameterPiece> &Pieces,
                      const TargetRegInfo &TRI) {
  for (auto &Piece : Pieces) {
    if (Piece.Location.Kind == SourceABICarrierKind::Stack)
      Piece.CarrierBytes = Piece.Location.ValueBytes;
    else if (Piece.Location.Kind == SourceABICarrierKind::IntegerRegister)
      Piece.CarrierBytes = TRI.integerReturnWordBytes();
    else
      Piece.CarrierBytes =
          std::max<uint16_t>(TRI.FullRegWidth, Piece.Location.ValueBytes);
  }
}
} // namespace

std::optional<SourceParameterPlacement> source_placement::placeMIPS(
    const TargetRegInfo &TRI, BinaryFormat F, const TypeRef &ReturnType,
    llvm::ArrayRef<TypeRef> ParamTypes, std::optional<unsigned> FixedCount,
    InstructionMode EntryMode) {
  const bool ComplexResult =
      !FixedCount && sourceComplexComponentBytes(ReturnType);
  if (F != BinaryFormat::ELF || !ReturnType ||
      (!ComplexResult && ReturnType->Kind != NdTypeKind::Void &&
       ((!isIntegerScalar(ReturnType) && !isFloatingScalar(ReturnType)) ||
        ReturnType->Size > (ReturnType->Kind == NdTypeKind::Int
                                ? 2 * TRI.integerReturnWordBytes()
                                : 8))))
    return std::nullopt;
  // The MIPS16 body receives the leading floating arguments in GPRs.
  // Its classic entry stub is a separate function with ordinary FP carriers.
  const bool MIPS16 = EntryMode == InstructionMode::MIPS16;
  if (MIPS16 && isMIPS64(TRI.TheArch))
    return std::nullopt;
  ParameterCursor Cursor{TRI,        TRI.integerArgumentLayout(F), MIPS16, 0, 0,
                         !FixedCount};
  SourceParameterPlacement Result;
  for (const TypeRef &Type : ParamTypes) {
    std::vector<SourceParameterPiece> Pieces;
    if (!Cursor.appendScalar(
            Type, !FixedCount || Result.Parameters.size() < *FixedCount,
            Pieces))
      break;
    Result.Parameters.push_back(std::move(Pieces));
  }
  return Result;
}

std::optional<mips::RecordCallPlacement>
mips::placeRecordCall(Arch Architecture, BinaryFormat Format,
                      const TypeRef &ReturnType,
                      llvm::ArrayRef<TypeRef> Parameters, bool Variadic) {
  // EABI passes a record wider than a word by reference, which these
  // placements of a record's words do not describe.
  if (!isMIPS(Architecture) || isMIPSEABI(Architecture) ||
      Format != BinaryFormat::ELF || Variadic || !ReturnType ||
      (ReturnType->Kind == NdTypeKind::Void && ReturnType->Size != 0))
    return std::nullopt;
  const auto &TRI = getTargetRegInfo(Architecture);
  const bool RecordResult = isRecord(ReturnType);
  if (RecordResult && !completeRecord(ReturnType, TRI))
    return std::nullopt;
  if (!RecordResult && ReturnType->Kind != NdTypeKind::Void &&
      ((!isIntegerScalar(ReturnType) && !isFloatingScalar(ReturnType)) ||
       (ReturnType->Size != 1 && ReturnType->Size != 2 &&
        ReturnType->Size != 4 && ReturnType->Size != 8) ||
       (ReturnType->Kind == NdTypeKind::Float && ReturnType->Size < 4) ||
       (ReturnType->Kind == NdTypeKind::Ptr &&
        ReturnType->Size != TRI.PointerSize)))
    return std::nullopt;
  RecordCallPlacement Result;
  ParameterCursor Cursor{TRI, TRI.integerArgumentLayout(Format), false, 0, 0,
                         true};
  const bool O32 = isMIPSO32(Architecture);
  if (RecordResult && (O32 || ReturnType->Size > 2 * TRI.FullRegWidth)) {
    Result.Arguments.ResultPointer =
        SourceABIValueLocation{SourceABICarrierKind::IntegerRegister,
                               Cursor.Layout.Registers[0], 0, TRI.PointerSize};
    ++Cursor.Next;
    Cursor.LeadingFloating = false;
    if (O32)
      Result.ReturnsResultPointer =
          true; // System V MIPS ABI, Function Return Values.
  } else if (RecordResult) {
    const bool Floating =
        ReturnType->Fields.size() <= 2 &&
        std::all_of(ReturnType->Fields.begin(), ReturnType->Fields.end(),
                    [](const TypeRef &Field) {
                      return Field->Kind == NdTypeKind::Float;
                    });
    if (Floating) {
      for (size_t I = 0; I < ReturnType->Fields.size(); ++I)
        Result.Result.push_back(registerPiece(
            SourceABICarrierKind::FloatingRegister, TRI.FPReturnRegs[I],
            ReturnType->FieldOffsets[I], ReturnType->Fields[I]->Size));
    } else {
      for (unsigned Offset = 0; Offset < ReturnType->Size;
           Offset += TRI.FullRegWidth) {
        const auto Bytes = static_cast<uint16_t>(
            std::min<unsigned>(TRI.FullRegWidth, ReturnType->Size - Offset));
        auto Piece = registerPiece(
            SourceABICarrierKind::IntegerRegister,
            Offset ? TRI.IntReturnReg2 : TRI.IntReturnReg, Offset, Bytes);
        if (!archLittleEndian(Architecture))
          Piece.RegisterBitOffset = (TRI.FullRegWidth - Bytes) * 8;
        Result.Result.push_back(Piece);
      }
    }
  } else if (ReturnType->Kind != NdTypeKind::Void) {
    const bool Floating = ReturnType->Kind == NdTypeKind::Float;
    if (O32 && !Floating && ReturnType->Size == 8) {
      const bool Little = archLittleEndian(Architecture);
      Result.Result.push_back(
          registerPiece(SourceABICarrierKind::IntegerRegister, TRI.IntReturnReg,
                        Little ? 0 : 4, 4));
      Result.Result.push_back(
          registerPiece(SourceABICarrierKind::IntegerRegister,
                        TRI.IntReturnReg2, Little ? 4 : 0, 4));
    } else {
      Result.Result.push_back(registerPiece(
          Floating ? SourceABICarrierKind::FloatingRegister
                   : SourceABICarrierKind::IntegerRegister,
          Floating ? TRI.FPReturnReg : TRI.IntReturnReg, 0, ReturnType->Size));
    }
  }
  setCarrierWidths(Result.Result, TRI);
  bool HasRecord = RecordResult;
  for (const TypeRef &Type : Parameters) {
    auto &Pieces = Result.Arguments.Parameters.emplace_back();
    if (!isRecord(Type)) {
      if (!Cursor.appendScalar(Type, true, Pieces) ||
          (Type->Kind == NdTypeKind::Ptr && Type->Size != TRI.PointerSize))
        return std::nullopt;
      setCarrierWidths(Pieces, TRI);
      continue;
    }
    if (!completeRecord(Type, TRI))
      return std::nullopt;
    HasRecord = true;
    Cursor.LeadingFloating = false;
    if (O32)
      Cursor.Next = alignedO32ArgumentSlot(Cursor.Next, Type);
    size_t Field = 0;
    for (unsigned Offset = 0; Offset < Type->Size;
         Offset += Cursor.Layout.SlotBytes, ++Cursor.Next) {
      const auto Bytes = static_cast<uint16_t>(
          std::min<unsigned>(Cursor.Layout.SlotBytes, Type->Size - Offset));
      if (Cursor.Next >= Cursor.Layout.Registers.size()) {
        // Record tails keep their memory byte address, including a partial
        // big-endian slot. They are not right-justified narrow integers.
        Pieces.push_back(
            stackPiece(Cursor.Layout.EntryStackBase +
                           (Cursor.Next - Cursor.Layout.Registers.size()) *
                               Cursor.Layout.SlotBytes,
                       Offset, Bytes));
        continue;
      }
      while (Field < Type->Fields.size() && Type->FieldOffsets[Field] < Offset)
        ++Field;
      const bool Floating =
          !O32 && Field < Type->Fields.size() &&
          Type->FieldOffsets[Field] == Offset &&
          Type->Fields[Field]->Kind == NdTypeKind::Float &&
          Type->Fields[Field]->Size == Cursor.Layout.SlotBytes;
      auto Piece =
          registerPiece(Floating ? SourceABICarrierKind::FloatingRegister
                                 : SourceABICarrierKind::IntegerRegister,
                        Floating ? mipsreg::w(12 + Cursor.Next)
                                 : Cursor.Layout.Registers[Cursor.Next],
                        Offset, Bytes);
      if (!Floating && !archLittleEndian(Architecture))
        Piece.RegisterBitOffset = (Cursor.Layout.SlotBytes - Bytes) * 8;
      Pieces.push_back(Piece);
    }
    setCarrierWidths(Pieces, TRI);
  }
  return HasRecord ? std::optional(std::move(Result)) : std::nullopt;
}

unsigned mips::alignedO32ArgumentSlot(unsigned Next, const TypeRef &Type) {
  const bool AlignPair =
      isRecord(Type) ? Type->Alignment == 8 : Type->Size == 8;
  return AlignPair ? (Next + 1u) & ~1u : Next;
}

namespace {
bool hasByteFields(const TypeRef &Type,
                   llvm::ArrayRef<SourceAggregateMember> Members) {
  return !Members.empty() && Members.size() == Type->Size &&
         llvm::all_of(llvm::enumerate(Members), [](const auto &Item) {
           const auto &M = Item.value();
           return M.ByteOffset == Item.index() &&
                  M.Type->Kind == NdTypeKind::Int && M.Type->Size == 1;
         });
}

bool fieldsShareIntegerWord(const TypeRef &Type,
                            llvm::ArrayRef<SourceABIValueLocation> Locations,
                            llvm::ArrayRef<SourceAggregateMember> Members) {
  return Members.size() > 1 && Locations.size() == 1 &&
         (Locations.front().Kind == SourceABICarrierKind::IntegerRegister ||
          Locations.front().Kind == SourceABICarrierKind::Stack) &&
         Locations.front().ValueBytes == Type->Size &&
         (Type->Size == 2 || Type->Size == 4 || Type->Size == 8);
}
} // namespace

bool mips::usesIntegerRecordWords(Arch Architecture,
                                  const SourceParameterTypeHint &P) {
  if (!isRecord(P.Type))
    return false;
  if (isMIPSO32(Architecture))
    return true;
  const auto Members = sourceValueMembers(P.Type);
  return hasByteFields(P.Type, Members) ||
         fieldsShareIntegerWord(P.Type, P.Components, Members);
}

bool mips::isByteRecord(const TypeRef &Type) {
  return isRecord(Type) && hasByteFields(Type, sourceValueMembers(Type));
}

bool mips::isPackedRecordWord(
    const TypeRef &Type, llvm::ArrayRef<SourceABIValueLocation> Locations) {
  return isRecord(Type) &&
         fieldsShareIntegerWord(Type, Locations, sourceValueMembers(Type));
}

bool mips::isSplitRecordScalar(const SourceParameterTypeHint &P) {
  return P.Components.size() == 2 && P.Type->Size == 8 &&
         (P.Type->Kind == NdTypeKind::Int || P.Type->Kind == NdTypeKind::Float);
}

/// A partial record word occupies the low or high end of its GPR. Retain
/// its physical width and bit position for both argument and result consumers.
static SourceABIValueLocation
recordLocation(const SourceParameterPiece &Piece) {
  auto Location = Piece.Location;
  if (Location.Kind == SourceABICarrierKind::IntegerRegister &&
      Location.ValueBytes < Piece.CarrierBytes) {
    Location.CarrierBytes = Piece.CarrierBytes;
    Location.RegisterByteOffset = Piece.RegisterBitOffset / 8;
  }
  return Location;
}

static bool bindRecordABI(SourceFunctionTypeHint &Hint, Arch Architecture,
                          const mips::RecordCallPlacement &Layout) {
  auto Bound = Hint;
  const auto Bind = [Architecture](
                        const TypeRef &Type,
                        llvm::ArrayRef<SourceParameterPiece> Pieces,
                        SourceABIValueLocation &Scalar,
                        std::vector<SourceABIValueLocation> &Components,
                        bool Argument) {
    Scalar = {};
    Components.clear();
    if (Type->Kind == NdTypeKind::Void)
      return Pieces.empty();
    if (!isRecord(Type)) {
      if (Argument && isMIPSO32(Architecture) && Type->Size == 8 &&
          Pieces.size() == 2) {
        for (unsigned I = 0; I < 2; ++I) {
          const auto &P = Pieces[I];
          if (P.Offset != (archLittleEndian(Architecture) ? I : 1 - I) * 4 ||
              P.Location.ValueBytes != 4 || P.RegisterBitOffset || P.Indirect ||
              (P.Location.Kind != SourceABICarrierKind::IntegerRegister &&
               P.Location.Kind != SourceABICarrierKind::Stack))
            return false;
          Components.push_back(P.Location);
        }
        return true;
      }
      if (Pieces.size() != 1 || Pieces[0].Offset ||
          Pieces[0].RegisterBitOffset ||
          Pieces[0].Location.ValueBytes != Type->Size)
        return false;
      Scalar = Pieces[0].Location;
      return true;
    }
    // Flatten the record once for the byte, packed-word and member checks.
    const auto Members = sourceValueMembers(Type);
    if (hasByteFields(Type, Members) || (Argument && isMIPSO32(Architecture))) {
      if (Argument && isMIPSO32(Architecture)) {
        if (Members.empty() || llvm::any_of(Members, [](const auto &M) {
              return M.Type->Size > 8;
            }))
          return false;
      }
      unsigned Offset = 0;
      for (const auto &P : Pieces) {
        if (P.Indirect || P.Offset != Offset ||
            (P.Location.Kind != SourceABICarrierKind::IntegerRegister &&
             P.Location.Kind != SourceABICarrierKind::Stack))
          return false;
        Components.push_back(recordLocation(P));
        Offset += P.Location.ValueBytes;
      }
      return Offset == Type->Size;
    }
    if (Argument && Pieces.size() == 1 && !Pieces[0].Offset &&
        !Pieces[0].RegisterBitOffset && !Pieces[0].Indirect &&
        fieldsShareIntegerWord(Type, Pieces[0].Location, Members)) {
      Components.push_back(Pieces[0].Location);
      return true;
    }
    if (Members.empty() || Members.size() != Pieces.size())
      return false;
    for (size_t I = 0; I < Members.size(); ++I) {
      const auto &M = Members[I];
      const auto &P = Pieces[I];
      if (P.Offset != M.ByteOffset || P.Location.ValueBytes != M.Type->Size ||
          P.Indirect)
        return false;
      Components.push_back(recordLocation(P));
    }
    return true;
  };
  if (Layout.Arguments.ResultPointer) {
    Bound.ReturnLocation = *Layout.Arguments.ResultPointer;
    Bound.ReturnLocation.Kind = SourceABICarrierKind::IndirectResultPointer;
    Bound.ReturnComponents.clear();
  } else if (!Bind(Bound.ReturnType, Layout.Result, Bound.ReturnLocation,
                   Bound.ReturnComponents, false)) {
    return false;
  }
  for (size_t I = 0; I < Bound.Parameters.size(); ++I)
    if (!Bind(Bound.Parameters[I].Type, Layout.Arguments.Parameters[I],
              Bound.Parameters[I].Location, Bound.Parameters[I].Components,
              true))
      return false;
  Bound.Architecture = Architecture;
  Bound.HasExplicitABI = true;
  Bound.MIPSRecords = true;
  Bound.MIPSScalars.reset();
  Hint = std::move(Bound);
  return true;
}

bool mips::assignRecordSourceABI(SourceFunctionTypeHint &Hint,
                                 Arch Architecture, BinaryFormat Format) {
  std::vector<TypeRef> Types;
  for (const auto &P : Hint.Parameters) {
    if (P.TheRole != SourceParameterTypeHint::Role::Ordinary ||
        P.IndirectByValue)
      return false;
    Types.push_back(P.Type);
  }
  const auto Layout =
      placeRecordCall(Architecture, Format, Hint.ReturnType, Types);
  return Layout && bindRecordABI(Hint, Architecture, *Layout);
}

std::optional<SourceFunctionTypeHint>
mips::recordSourceABI(const BinaryImage &Img, const DebugContext &Debug,
                      va_t Entry,
                      std::vector<SourceParameterPiece> *ResultPieces) {
  if (ResultPieces)
    ResultPieces->clear();
  if (!Img.MIPS || Img.instructionModeAt(Entry) == InstructionMode::MIPS16)
    return std::nullopt;
  const auto FS = Debug.resolveFunction(Entry);
  if (!FS || FS->Addr != Entry || !FS->PlatformConvention || FS->IsVariadic ||
      !FS->ReturnType ||
      (!isUserFunctionDeclaration(*FS) &&
       !Debug.hasAuthenticatedFunctionSignatures()) ||
      (FS->ReturnType->Kind != NdTypeKind::Struct &&
       llvm::none_of(FS->Params, [](const auto &P) {
         return P.second && P.second->Kind == NdTypeKind::Struct;
       })))
    return std::nullopt;
  SourceFunctionTypeHint Candidate;
  Candidate.Origin = isUserFunctionDeclaration(*FS)
                         ? SourceFunctionTypeHint::OriginKind::ExplicitSource
                         : SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  Debug.completeType(FS->ReturnType);
  Candidate.ReturnType = FS->ReturnType;
  std::vector<TypeRef> Types;
  for (const auto &[Name, Type] : FS->Params) {
    if (!Type)
      return std::nullopt;
    Debug.completeType(Type);
    Candidate.Parameters.push_back({Name, Type});
    Types.push_back(Type);
  }
  auto Layout =
      placeRecordCall(Img.Arch, Img.abiFormat(), Candidate.ReturnType, Types);
  if (!Layout)
    return std::nullopt;
  // A machine body can operate on a pointer field as integer bits and split
  // or combine nested fields. Capture the physical result independently of
  // whether a typed call to this entry can also bind each source leaf.
  if (ResultPieces && FS->ReturnType->Kind == NdTypeKind::Struct) {
    if (Layout->ReturnsResultPointer) {
      // The o32 callee also returns the hidden address in v0. Capture its
      // reaching machine value at each return, before SSA removes the move.
      const auto &TRI = getTargetRegInfo(Img.Arch);
      ResultPieces->push_back(
          registerPiece(SourceABICarrierKind::IntegerRegister, TRI.IntReturnReg,
                        0, TRI.PointerSize));
      setCarrierWidths(*ResultPieces, TRI);
    } else {
      *ResultPieces = Layout->Result;
    }
  }
  if (bindRecordABI(Candidate, Img.Arch, *Layout))
    return Candidate;
  return std::nullopt;
}

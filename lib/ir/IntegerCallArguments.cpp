//===- IntegerCallArguments.cpp - Integer source-call carriers -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Match source parameter pieces to the flat integer operands of a call.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/IntegerCallArguments.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/MIPS/SourceRecordABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/lift/M68K/M68KRegisters.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <set>

using namespace neverd;

std::optional<FixedIntegerCallArguments>
neverd::fixedIntegerCallArguments(Arch A, BinaryFormat F,
                                  const TypeRef &ReturnType,
                                  llvm::ArrayRef<TypeRef> Parameters) {
  if ((A != Arch::X86 && A != Arch::X64 && A != Arch::AArch64 &&
       A != Arch::ARM && A != Arch::M68K && !isMIPS(A)) ||
      !ReturnType ||
      Parameters.size() > static_cast<size_t>(limits::kMaxBoundSourceCallArgs))
    return std::nullopt;
  const auto Scalar = [&](const TypeRef &Type) {
    return Type &&
           (Type->Size == 1 || Type->Size == 2 || Type->Size == 4 ||
            Type->Size == 8) &&
           (Type->Kind == NdTypeKind::Int ||
            (Type->Kind == NdTypeKind::Ptr &&
             Type->Size == getTargetRegInfo(A).PointerSize) ||
            (Type->Kind == NdTypeKind::Struct && Type->IsEnum));
  };
  if ((ReturnType->Kind != NdTypeKind::Void && !Scalar(ReturnType)) ||
      !llvm::all_of(Parameters, Scalar))
    return std::nullopt;
  const auto Placement = placeSourceParameters(A, F, ReturnType, Parameters);
  if (!Placement || Placement->ResultPointer ||
      Placement->Parameters.size() != Parameters.size())
    return std::nullopt;
  FixedIntegerCallArguments Result;
  if (A == Arch::M68K && F == BinaryFormat::ELF &&
      ReturnType->Kind == NdTypeKind::Ptr)
    Result.PointerResultRegister = m68k::PointerResult;
  for (size_t I = 0; I < Parameters.size(); ++I) {
    const auto &Pieces = Placement->Parameters[I];
    // AAPCS passes a 64-bit integer in an even-odd register pair, its low
    // word in the first: one parameter of both, which a call binds joined
    // (LowToMedConverter::bindIntegerCall).
    if (A == Arch::ARM && archLittleEndian(A) && Parameters[I]->Size == 8 &&
        Pieces.size() == 2 &&
        llvm::none_of(Pieces,
                      [](const auto &Piece) {
                        return Piece.Indirect ||
                               Piece.Location.Kind !=
                                   SourceABICarrierKind::IntegerRegister ||
                               Piece.Location.ValueBytes != 4;
                      }) &&
        Pieces[0].Offset == 0 && Pieces[1].Offset == 4 &&
        Pieces[1].Location.RegisterOffset ==
            Pieces[0].Location.RegisterOffset + 4) {
      Result.Parameters.push_back({SourceABICarrierKind::IntegerRegister,
                                   Pieces[0].Location.RegisterOffset, 0, 8});
      continue;
    }
    if (Pieces.size() != 1 || Pieces[0].Indirect || Pieces[0].Offset ||
        Pieces[0].Location.ValueBytes != Parameters[I]->Size)
      return std::nullopt;
    const auto &Location = Pieces[0].Location;
    if (Location.Kind != SourceABICarrierKind::IntegerRegister &&
        Location.Kind != SourceABICarrierKind::Stack)
      return std::nullopt;
    Result.Parameters.push_back({Location.Kind, Location.RegisterOffset,
                                 Location.EntryStackOffset,
                                 Location.ValueBytes});
  }
  return Result;
}

std::optional<IntegerCallArguments>
neverd::integerCallArguments(Arch A, BinaryFormat F, const TypeRef &ReturnType,
                             llvm::ArrayRef<TypeRef> Parameters) {
  if (!ReturnType)
    return std::nullopt;
  IntegerCallArguments Result;
  std::optional<SourceParameterPlacement> Placement;
  bool MIPSRecords = false;
  if (isMIPS(A) &&
      ((ReturnType->Kind == NdTypeKind::Struct && !ReturnType->IsEnum) ||
       llvm::any_of(Parameters, [](const TypeRef &T) {
         return T && T->Kind == NdTypeKind::Struct && !T->IsEnum;
       }))) {
    auto Record = mips::placeRecordCall(A, F, ReturnType, Parameters);
    if (!Record || ReturnType->Kind == NdTypeKind::Float)
      return std::nullopt;
    if (ReturnType->Kind == NdTypeKind::Struct && !ReturnType->IsEnum &&
        !Record->ReturnsResultPointer) {
      // An n32/n64 hidden pointer does not define v0 after the call.
      // Only expose the direct result when its full object occupies one GPR.
      if (Record->Arguments.ResultPointer || Record->Result.size() != 1)
        return std::nullopt;
      const auto &P = Record->Result.front();
      if (P.Location.Kind != SourceABICarrierKind::IntegerRegister ||
          P.Location.RegisterOffset != getTargetRegInfo(A).IntReturnReg ||
          P.Offset || P.Location.ValueBytes != ReturnType->Size)
        return std::nullopt;
      Result.RecordResult =
          IntegerCallArgumentPiece{0,     P.Offset,       P.Location.ValueBytes,
                                   false, P.CarrierBytes, P.RegisterBitOffset};
    }
    Placement = std::move(Record->Arguments);
    MIPSRecords = true;
  } else
    Placement = placeSourceParameters(A, F, ReturnType, Parameters);
  if (!Placement || Placement->Parameters.size() != Parameters.size())
    return std::nullopt;
  const auto Layout = getTargetRegInfo(A).sourceIntegerArgumentLayout(F);
  const auto IntegerRegisters = Layout.Registers;
  if (!Layout.SlotBytes)
    return std::nullopt;
  std::set<unsigned> Registers;
  if (Placement->ResultPointer) {
    // Only these conventions both place the hidden pointer first and return
    // it in the ordinary integer result register. Other result transports
    // need their own adapter; an address parameter alone proves none.
    if (!(isMIPSO32(A) && F == BinaryFormat::ELF) &&
        (F != BinaryFormat::COFF || (A != Arch::X64 && A != Arch::X86)))
      return std::nullopt;
    const auto &Pointer = *Placement->ResultPointer;
    if (Pointer.ValueBytes != getTargetRegInfo(A).PointerSize)
      return std::nullopt;
    if (A == Arch::X64 || isMIPSO32(A)) {
      if (IntegerRegisters.empty() ||
          Pointer.Kind != SourceABICarrierKind::IntegerRegister ||
          Pointer.RegisterOffset != IntegerRegisters.front())
        return std::nullopt;
      Registers.insert(0);
      Result.Registers = 1;
    } else if (Pointer.Kind != SourceABICarrierKind::Stack ||
               Pointer.EntryStackOffset != Layout.EntryStackBase) {
      return std::nullopt;
    }
    Result.ResultPointer = 0;
    Result.Positions = 1;
  }
  for (size_t I = 0; I < Parameters.size(); ++I) {
    const auto &Type = Parameters[I];
    const auto &Pieces = Placement->Parameters[I];
    if (!Type || !Type->Size || Type->Kind == NdTypeKind::Float ||
        Pieces.empty())
      return std::nullopt;
    IntegerCallParameter Parameter;
    for (const auto &Piece : Pieces) {
      const auto &Location = Piece.Location;
      if (!Location.ValueBytes ||
          (Piece.Indirect &&
           (Pieces.size() != 1 || Piece.Offset != 0 ||
            Location.ValueBytes != getTargetRegInfo(A).PointerSize)))
        return std::nullopt;
      Parameter.Indirect = Piece.Indirect;
      unsigned Argument = 0;
      if (Location.Kind == SourceABICarrierKind::IntegerRegister) {
        const auto It = llvm::find(IntegerRegisters, Location.RegisterOffset);
        if (It == IntegerRegisters.end() ||
            Location.ValueBytes > Layout.SlotBytes)
          return std::nullopt;
        Argument = static_cast<unsigned>(It - IntegerRegisters.begin());
        Registers.insert(Argument);
        Result.Registers = std::max(Result.Registers, Argument + 1);
      } else if (Location.Kind == SourceABICarrierKind::Stack) {
        if (!Piece.Indirect && Type->Alignment > Layout.SlotBytes &&
            !(A == Arch::X86 && F == BinaryFormat::COFF) && !isMIPS(A) &&
            A != Arch::M68K)
          return std::nullopt;
        const int64_t Offset =
            Location.EntryStackOffset - Layout.EntryStackBase;
        // The placement names the value bytes. On m68k a narrow scalar
        // ends at the word boundary, but the call reads the enclosing word.
        const bool Narrow =
            A == Arch::M68K && Location.ValueBytes < Layout.SlotBytes;
        const auto Within = Narrow ? Layout.SlotBytes - Location.ValueBytes : 0;
        if (Offset < 0 || Offset % Layout.SlotBytes != Within)
          return std::nullopt;
        const uint64_t Slot = static_cast<uint64_t>(Offset) / Layout.SlotBytes;
        if (Slot >= static_cast<uint64_t>(limits::kMaxCallArgs))
          return std::nullopt;
        Argument = static_cast<unsigned>(IntegerRegisters.size() + Slot);
      } else {
        return std::nullopt;
      }
      for (unsigned Offset = 0; Offset < Location.ValueBytes;
           Offset += Layout.SlotBytes, ++Argument) {
        const unsigned Bytes =
            std::min<unsigned>(Layout.SlotBytes, Location.ValueBytes - Offset);
        if (Argument >= static_cast<unsigned>(limits::kMaxCallArgs) ||
            (!Piece.Indirect && Piece.Offset + Offset + Bytes > Type->Size))
          return std::nullopt;
        IntegerCallArgumentPiece Bound{
            Argument, static_cast<uint16_t>(Piece.Offset + Offset),
            static_cast<uint16_t>(Bytes)};
        if (MIPSRecords && Type->Kind == NdTypeKind::Struct && !Type->IsEnum) {
          Bound.CarrierBytes = Layout.SlotBytes;
          // The flat call operand reads the whole stack slot. Record bytes
          // start at its lowest address, unlike a narrow scalar's low bits.
          Bound.BitOffset =
              Location.Kind == SourceABICarrierKind::Stack
                  ? (archLittleEndian(A) ? 0 : (Layout.SlotBytes - Bytes) * 8)
                  : Piece.RegisterBitOffset;
        }
        Parameter.Pieces.push_back(Bound);
        Result.Positions = std::max(Result.Positions, Argument + 1);
      }
    }
    if (!Parameter.Indirect) {
      // Big-endian register pairs arrive high word first. Validate and
      // assemble by significance while retaining each physical argument index.
      std::sort(
          Parameter.Pieces.begin(), Parameter.Pieces.end(),
          [](const auto &L, const auto &R) { return L.Offset < R.Offset; });
      unsigned Covered = 0;
      for (const auto &Piece : Parameter.Pieces) {
        if (Piece.Offset != Covered)
          return std::nullopt;
        Covered += Piece.Bytes;
      }
      if (Covered != Type->Size)
        return std::nullopt;
    }
    Result.Parameters.push_back(std::move(Parameter));
  }
  // These counts describe a dense register prefix. Never let an ABI's
  // alignment gap become an invented argument-register read.
  if (Registers.size() != Result.Registers)
    return std::nullopt;
  return Result;
}

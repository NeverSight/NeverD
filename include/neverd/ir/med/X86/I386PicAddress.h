//===- I386PicAddress.h - CFG-authenticated i386 PC arithmetic --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_MED_X86_I386PICADDRESS_H
#define NEVERD_IR_MED_X86_I386PICADDRESS_H
#include "neverd/ir/Limits.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace neverd {
/// The address of the `call 1f; 1: pop reg` whose return address \p Value is,
/// by which position-independent code reads its own address.  The pop is all
/// that reads the word the call pushes, which lies below the stack pointer
/// from then on.
inline std::optional<va_t> i386GetPcCall(const BinaryImage &Image,
                                         const MedVar &Value) {
  constexpr uint8_t CallNext[] = {0xE8, 0, 0, 0, 0};
  constexpr uint8_t PopOpcode = 0x58, PopRegisterMask = 0x07;
  if (Image.Arch != Arch::X86 || !Value.isConst() || Value.Size != 4 ||
      Value.ConstVal < sizeof(CallNext))
    return std::nullopt;
  const va_t Call = Value.ConstVal - sizeof(CallNext);
  const uint8_t *Bytes = Image.readVA(Call, sizeof(CallNext) + 1);
  if (!Bytes || !std::equal(std::begin(CallNext), std::end(CallNext), Bytes) ||
      (Bytes[sizeof(CallNext)] & ~PopRegisterMask) != PopOpcode)
    return std::nullopt;
  return Call;
}

/// Folds only COPY/ADD/zero-extension expressions rooted at exactly one
/// authenticated call-next/POP occurrence, and reloads of what such an
/// expression stored: \p Reloads lists every value a LOAD may read, as the
/// view's frame-reload proof decides, or returns false. Equal numeric values
/// elsewhere carry no permission to use the original image's address space.
template <typename LookupDefinition, typename ReloadSources>
std::optional<uint64_t>
foldI386PicAddress(const MedFunc &Function, const MedVar &Address,
                   LookupDefinition Lookup, ReloadSources Reloads) {
  if (Function.I386GetPcModels.empty() || Address.isConst())
    return std::nullopt;
  auto key = [](const MedVar &Value) {
    return std::tuple(Value.Kind, Value.Id, Value.SSAVer, Value.Size,
                      Value.RegOff, Value.RenameTag, Value.TheArch);
  };
  using Key = decltype(key(Address));
  struct Folded {
    uint64_t Value = 0;
    unsigned GetPcRoots = 0;
  };
  std::set<Key> Active;
  auto atSize = [](uint64_t Value, uint16_t Size) {
    if (Size == 0 || Size >= 8)
      return Value;
    return Value & ((uint64_t(1) << (Size * 8)) - 1);
  };
  std::function<std::optional<Folded>(const MedVar &, unsigned)> Visit =
      [&](const MedVar &Value, unsigned Depth) -> std::optional<Folded> {
    if (Depth > ::neverd::limits::ir::
                    kI386PicAddressFoldI386PicAddressVisitDepthLimit ||
        Value.Size == 0)
      return std::nullopt;
    if (Value.isConst()) {
      if (isAddressProvenance(Value.Provenance))
        return std::nullopt;
      return Folded{atSize(Value.ConstVal, Value.Size), 0};
    }

    const Key Identity = key(Value);
    if (!Active.insert(Identity).second)
      return std::nullopt;
    auto Leave = [&](std::optional<Folded> Result) {
      Active.erase(Identity);
      return Result;
    };

    std::optional<uint32_t> AuthenticatedPC;
    for (const MedI386GetPcModel &Model : Function.I386GetPcModels) {
      if (key(Model.Value) != Identity)
        continue;
      if (AuthenticatedPC && *AuthenticatedPC != Model.PCValue)
        return Leave(std::nullopt);
      AuthenticatedPC = Model.PCValue;
    }
    if (AuthenticatedPC)
      return Leave(Folded{atSize(*AuthenticatedPC, Value.Size), 1});

    const MedOp *Def = Lookup(Value);
    if (!Def || Def->Output.Size != Value.Size)
      return Leave(std::nullopt);
    if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
        Def->Inputs[0].Size == Def->Output.Size)
      return Leave(Visit(Def->Inputs[0], Depth + 1));
    if (Def->Opcode == NdOp::INT_ZEXT && Def->NumInputs == 1 &&
        Def->Inputs[0].Size == 4 && Def->Output.Size >= Def->Inputs[0].Size) {
      auto Input = Visit(Def->Inputs[0], Depth + 1);
      if (Input)
        Input->Value = atSize(Input->Value, Def->Output.Size);
      return Leave(std::move(Input));
    }
    // clang -O0 spills the PC and the GOT address to frame slots and reloads
    // them at each use: a reload is what every store reaching it wrote.
    if (Def->Opcode == NdOp::LOAD) {
      std::vector<MedVar> Sources;
      if (!Reloads(*Def, Sources) || Sources.empty())
        return Leave(std::nullopt);
      std::optional<Folded> Agreed;
      for (const MedVar &Source : Sources) {
        if (Source.Size != Def->Output.Size)
          return Leave(std::nullopt);
        const std::optional<Folded> Stored = Visit(Source, Depth + 1);
        if (!Stored || (Agreed && (Agreed->Value != Stored->Value ||
                                   Agreed->GetPcRoots != Stored->GetPcRoots)))
          return Leave(std::nullopt);
        Agreed = Stored;
      }
      return Leave(Agreed);
    }
    if (Def->Opcode != NdOp::INT_ADD || Def->NumInputs != 2)
      return Leave(std::nullopt);
    auto Left = Visit(Def->Inputs[0], Depth + 1);
    auto Right = Visit(Def->Inputs[1], Depth + 1);
    if (!Left || !Right || Left->GetPcRoots + Right->GetPcRoots > 1)
      return Leave(std::nullopt);
    return Leave(Folded{atSize(Left->Value + Right->Value, Def->Output.Size),
                        Left->GetPcRoots + Right->GetPcRoots});
  };

  auto Result = Visit(Address, 0);
  if (!Result || Result->GetPcRoots != 1)
    return std::nullopt;
  return Result->Value;
}

/// foldI386PicAddress where no reload is proven.
template <typename LookupDefinition>
std::optional<uint64_t> foldI386PicAddress(const MedFunc &Function,
                                           const MedVar &Address,
                                           LookupDefinition Lookup) {
  return foldI386PicAddress(
      Function, Address, Lookup,
      [](const MedOp &, std::vector<MedVar> &) { return false; });
}
} // namespace neverd
#endif

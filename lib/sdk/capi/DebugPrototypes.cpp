//===- DebugPrototypes.cpp - What debug information declares --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DebugPrototypes.h"

#include "neverd/debug/PDBLoader.h"
#include "neverd/debug/ProcedureSignature.h"
#include "neverd/loader/BinaryImage.h"

#include <optional>
#include <utility>
#include <vector>

using namespace neverd;

std::shared_ptr<const fast::StatedFunctions>
neverd::sdk::debugInfoPrototypes(const BinaryImage &Img, DebugInfoKind Kind,
                                 const DebugContext *Debug) {
  auto Table = std::make_shared<fast::StatedFunctions>();
  if (Kind != DebugInfoKind::PDB || !Debug || Img.Arch != Arch::X64 ||
      Img.abiFormat() != BinaryFormat::COFF)
    return Table;
  const ProcedureSignatures &Signatures =
      static_cast<const PDBDebugContext &>(*Debug).procedureSignatures();
  std::vector<std::optional<fast::StatedFunction>> Placed(
      Signatures.Distinct.size());
  for (size_t I = 0; I < Placed.size(); ++I) {
    const ProcedureSignature &Signature = Signatures.Distinct[I];
    // Of the conventions a source can name, only a vector one places
    // arguments otherwise here, and that has no name in the context.
    if (Signature.Convention == DebugCallConv::Unknown ||
        Signature.MayLackParameters)
      continue;
    const CallSignature Call = microsoftCallSignature(Signature);
    Placed[I] = fast::statedFunction(Img.Arch, Img.abiFormat(), Call.Result,
                                     Call.Parameters, Signature.Variadic);
  }
  const auto &Procedures = Signatures.Procedures;
  Table->reserve(Procedures.size());
  for (size_t I = 0; I < Procedures.size();) {
    // One entry has the signature of each procedure the linker found alike.
    const va_t Entry = Procedures[I].Address;
    std::optional<fast::StatedFunction> Function;
    for (const size_t First = I;
         I < Procedures.size() && Procedures[I].Address == Entry; ++I) {
      // Types that differ in what they name only have one signature.
      if (I != First && Procedures[I].Signature == Procedures[I - 1].Signature)
        continue;
      if (const auto &One = Placed[Procedures[I].Signature])
        Function =
            Function ? fast::statedOfBoth(std::move(*Function), *One) : *One;
    }
    if (Function)
      Table->add(Entry, std::move(*Function));
  }
  return Table;
}

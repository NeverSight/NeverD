//===- DebugPrototypes.cpp - What debug information declares --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DebugPrototypes.h"

#include "neverd/debug/PDBLoader.h"
#include "neverd/debug/ProcedureSignature.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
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
  if (Signatures.Procedures.empty())
    return Table;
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
  std::vector<va_t> FirstEntry(Placed.size(), InvalidVA);
  Table->reserve(Procedures.size(), std::min(Procedures.size(), Placed.size()));
  for (size_t I = 0; I < Procedures.size();) {
    const size_t Begin = I;
    const va_t Entry = Procedures[I].Address;
    while (I < Procedures.size() && Procedures[I].Address == Entry)
      ++I;
    // Entries are sorted by address, then by signature and type. Distinct
    // types can have one calling convention and the same argument places.
    const uint32_t Signature = Procedures[Begin].Signature;
    if (Signature == Procedures[I - 1].Signature) {
      if (Placed[Signature] && !Table->share(Entry, FirstEntry[Signature])) {
        Table->add(Entry, *Placed[Signature]);
        FirstEntry[Signature] = Entry;
      }
      continue;
    }
    // When the linker gives unlike declarations one address, only their
    // common facts apply to that address.
    std::optional<fast::StatedFunction> Function;
    for (size_t J = Begin; J < I; ++J) {
      if (J != Begin && Procedures[J].Signature == Procedures[J - 1].Signature)
        continue;
      if (const auto &One = Placed[Procedures[J].Signature])
        Function =
            Function ? fast::statedOfBoth(std::move(*Function), *One) : *One;
    }
    if (Function)
      Table->add(Entry, std::move(*Function));
  }
  return Table;
}

//===- MedFixedArityBounds.cpp - What a fixed-arity callee takes ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The most integer register arguments each direct callee nothing describes
/// takes, as the calls of a run show it: where some call shows the callee of
/// fixed arity, the first register some way into any of its calls leaves
/// holding an earlier call's leftover ends the arguments of every call.
///
//===----------------------------------------------------------------------===//

#include "MedABIPassDetail.h"

#include "neverd/Common.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <optional>
#include <set>
#include <string>
#include <vector>

namespace neverd {

namespace {

/// The name the function table gives the call's target, or its address.
std::string targetName(const std::map<va_t, std::string> &FuncNames,
                       va_t Target) {
  const auto Named = FuncNames.find(Target);
  return Named != FuncNames.end()
             ? Named->second
             : (kAutoFuncPrefix + llvm::utohexstr(Target)).str();
}

} // namespace

std::string fixedArityCalleeName(const BinaryImage &Img,
                                 const std::map<va_t, std::string> &FuncNames,
                                 const RelocationSymbolIndex *RelocationSymbols,
                                 const MedOp &Call) {
  const va_t Target = Call.NumInputs && Call.Inputs[0].isConst()
                          ? static_cast<va_t>(Call.Inputs[0].ConstVal)
                          : 0;
  std::string Name = targetName(FuncNames, Target);
  if (llvm::StringRef(Name).starts_with(kAutoFuncPrefix))
    if (std::string Import = importCalleeName(Img, Target); !Import.empty())
      Name = std::move(Import);
  if (Target == 0 || llvm::StringRef(Name).starts_with(kAutoFuncPrefix))
    if (std::string Relocated =
            relocCalleeName(Img, Call.Addr, RelocationSymbols);
        !Relocated.empty())
      Name = std::move(Relocated);
  return Name;
}

FixedArityBounds
fixedArityBounds(llvm::ArrayRef<const MedFunc *> Funcs, Arch TheArch,
                 const BinaryImage &Img,
                 const std::map<va_t, std::string> &FuncNames,
                 const RelocationSymbolIndex *RelocationSymbols,
                 const std::map<va_t, int> &CalleeRegArity) {
  FixedArityBounds Bounds;
  // System V's AL says whether a call passes a count of vector registers;
  // Go code takes its arguments in an order of its own.
  if (TheArch != Arch::X64 || Img.abiFormat() != BinaryFormat::ELF ||
      Img.ExceptionMetadata.GoModule)
    return Bounds;
  const libc::LibCVariant LibC = libc::libcVariantOf(Img);
  struct Site {
    const MedFunc *Func;
    const MedBlock *Block;
    size_t Op;
  };
  // The calls of each callee nothing describes, which of those callees some
  // call shows of fixed arity, and the callees something describes.
  std::map<std::string, std::vector<Site>, std::less<>> Sites;
  std::set<std::string, std::less<>> Fixed, Described;
  for (const MedFunc *Func : Funcs)
    for (const MedBlock &Block : Func->Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
          continue;
        const va_t Target = static_cast<va_t>(Op.Inputs[0].ConstVal);
        std::string Name =
            fixedArityCalleeName(Img, FuncNames, RelocationSymbols, Op);
        // The recovered arity of the routine at the target describes it,
        // unless a relocation names another symbol than the target's own
        // (an external callee) or the target is an import's stub, whose own
        // reads are not the import's.
        const auto Arity = CalleeRegArity.find(Target);
        const bool Summarized =
            Arity != CalleeRegArity.end() && Arity->second >= 0 &&
            Name == targetName(FuncNames, Target) && !Img.findImportAt(Target);
        if (Summarized || Op.CalleeRegisterArgs >= 0 ||
            Op.CalleeVariadicFrom >= 0 || Op.SourceCallHint ||
            libc::libcArityForSymbol(Name, LibC,
                                     getTargetRegInfo(TheArch).PointerSize)) {
          Described.insert(std::move(Name));
          continue;
        }
        if (Op.VariadicVectorCount == MedOp::NoVectorCount)
          Fixed.insert(Name);
        Sites[std::move(Name)].push_back({Func, &Block, I});
      }
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  const IntegerArgumentLayout Layout =
      TRI.integerArgumentLayout(BinaryFormat::ELF);
  // Per function, what its calls leave and where its values are defined,
  // built for the first call that asks.
  struct Indexes {
    std::optional<ValuesLeftByCalls> Leftovers;
    std::optional<MedDefSiteIndex> Definitions;
    std::optional<MedBlockIdIndex> Blocks;
  };
  std::map<const MedFunc *, Indexes> PerFunction;
  for (const std::string &Name : Fixed) {
    if (Described.count(Name))
      continue;
    int Bound = static_cast<int>(Layout.Registers.size());
    for (const Site &S : Sites[Name]) {
      Indexes &Index = PerFunction[S.Func];
      if (!Index.Leftovers) {
        Index.Leftovers.emplace(*S.Func);
        Index.Definitions.emplace(*S.Func);
        Index.Blocks.emplace(*S.Func);
      }
      for (int Slot = 0; Slot < Bound; ++Slot) {
        const std::optional<MedVar> Value = findReachingArgReg(
            *S.Func, TRI, TheArch, S.Block->Id, Slot, Layout,
            /*AllowUnknownLiveIn=*/false, nullptr, nullptr,
            static_cast<int>(S.Op), BinaryFormat::ELF, &*Index.Blocks);
        if (Value &&
            leftOnlyByCallsOnSomeWay(*Value, Layout.Registers[Slot],
                                     *Index.Leftovers, *Index.Definitions)) {
          Bound = Slot;
          break;
        }
      }
    }
    if (Bound < static_cast<int>(Layout.Registers.size()))
      Bounds.emplace(Name, Bound);
  }
  return Bounds;
}

} // namespace neverd

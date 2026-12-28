//===- LLVMCLocalNames.cpp - Names of a function's stack variables -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What LLVM C calls the objects of a frame: what the program calls them,
/// apart from everything else the function's code names, or their place.
///
//===----------------------------------------------------------------------===//

#include "../CVariableName.h"
#include "LLVMCWriter.h"

#include "neverd/ir/FrameRegion.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InstrTypes.h"

namespace neverd {

bool LLVMCWriter::namesParameter(llvm::StringRef Name) const {
  return CurrentFunction &&
         llvm::any_of(CurrentFunction->args(),
                      [&](const llvm::Argument &Parameter) {
                        const auto Known = ValNames.find(&Parameter);
                        return Known != ValNames.end() && Known->second == Name;
                      });
}

const llvm::StringSet<> &LLVMCWriter::fileScopeNames() const {
  if (FileScopeNames)
    return *FileScopeNames;
  llvm::StringSet<> &Names = FileScopeNames.emplace();
  if (!CurrentFunction)
    return Names;
  // An object nothing has printed yet has no identifier. It will get this one
  // unless another object of the name comes first.
  const auto AddObject = [&](va_t Addr) {
    if (const auto Known = ImageObjectNames.find(Addr);
        Known != ImageObjectNames.end())
      Names.insert(Known->second);
    else if (const auto Symbol = imageObjectSymbol(Addr); !Symbol.first.empty())
      Names.insert(canonicalizeCProjectionIdentifier(Symbol.first, "g"));
  };
  llvm::SmallVector<const llvm::Value *, 32> Work;
  for (const llvm::BasicBlock &Block : *CurrentFunction)
    for (const llvm::Instruction &Inst : Block) {
      if (const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst)) {
        const llvm::StringRef Routine = memoryRoutine(*Call);
        Names.insert(Routine.empty() ? printedCalleeName(*Call)
                                     : Routine.str());
      }
      Work.append(Inst.value_op_begin(), Inst.value_op_end());
    }
  llvm::SmallPtrSet<const llvm::Constant *, 32> Seen;
  while (!Work.empty()) {
    const auto *Constant = llvm::dyn_cast<llvm::Constant>(Work.pop_back_val());
    if (!Constant || !Seen.insert(Constant).second)
      continue;
    // An address prints as its own object or as a distance into the one it is
    // built from.
    if (const auto Addr = imageDataVA(Constant))
      AddObject(*Addr);
    if (const auto *Global = llvm::dyn_cast<llvm::GlobalValue>(Constant))
      Names.insert(globalIdentifier(*Global));
    else
      Work.append(Constant->value_op_begin(), Constant->value_op_end());
  }
  return Names;
}

std::optional<VariableSym> LLVMCWriter::debugFrameVariable(int64_t Disp) const {
  if (!Dbg || !FunctionEntry)
    return std::nullopt;
  if (const auto Hit = FrameDebugCache.find({Disp, 0});
      Hit != FrameDebugCache.end())
    return Hit->second;
  auto Found = Dbg->resolveFrameVariable(*FunctionEntry, Disp);
  if (Found && Found->IsParam)
    Found.reset();
  if (Found && !Found->Name.empty())
    Found->Name =
        nameApartFrom(cVariableName(Found->Name), [&](llvm::StringRef Name) {
          return (isFrameSlotName(Name) && Name != frameSlotName(Disp)) ||
                 namesParameter(Name) || fileScopeNames().contains(Name);
        });
  if (Found && Found->Type)
    Dbg->completeType(Found->Type);
  FrameDebugCache[{Disp, 0}] = Found;
  return Found;
}

std::string LLVMCWriter::frameObjectName(int64_t Disp, llvm::StringRef Wanted,
                                         llvm::StringRef Own) const {
  const auto IsTaken = [&](llvm::StringRef Name) {
    return Name != Own && UsedNames.count(Name.str());
  };
  std::string Name = Wanted.empty() || IsTaken(Wanted)
                         ? nameApartFrom(frameSlotName(Disp), IsTaken)
                         : Wanted.str();
  UsedNames.insert(Name);
  return Name;
}

} // namespace neverd

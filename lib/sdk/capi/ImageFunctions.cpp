//===- ImageFunctions.cpp - The functions an image lists ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ImageFunctions.h"

#include "ProgramMain.h"

#include "neverd/ArchSupport.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/FunctionNames.h"

#include <algorithm>
#include <map>
#include <stdexcept>

namespace neverd::sdk {

FunctionSymbolNames::FunctionSymbolNames(const BinaryImage &Img) : Img(Img) {
  ExportAt.reserve(Img.Exports.size());
  for (const Export &Exp : Img.Exports)
    ExportAt.try_emplace(Exp.Addr, &Exp);
}

ListedFunctionName
FunctionSymbolNames::operator()(const Symbol &Function) const {
  if (Function.Origin < NameOrigin::Stated)
    if (const auto Found = ExportAt.find(Function.Addr);
        Found != ExportAt.end() && !Found->second->Name.empty())
      return {Found->second->Name, NameOrigin::Stated};
  return {Img.functionListName(Function.Addr, Function.Name), Function.Origin};
}

std::set<va_t> refutedBoundaryGuesses(
    const BinaryImage &Img,
    llvm::ArrayRef<std::pair<va_t, std::string>> Discovered) {
  std::set<va_t> Refuted = Img.boundaryGuessFunctionStarts();
  if (!Refuted.empty())
    for (const auto &[Entry, Name] : Discovered)
      Refuted.erase(Entry);
  return Refuted;
}

bool detectsFunctions(const BinaryImage &Img) {
  // The COFF loader admits RISC-V only for linked EFI images. A raw image,
  // as an ESP app image or a PS-X EXE, holds the code of the processor its
  // loader names, and no list of functions beside its entry.
  if (Img.isELF() || Img.Format == BinaryFormat::Raw ||
      (Img.isCOFF() && isRISCV(Img.Arch)))
    return archLiftSupported(Img.Arch);
  return Img.Arch == Arch::X86 || Img.Arch == Arch::X64 ||
         Img.Arch == Arch::ARM || Img.Arch == Arch::AArch64;
}

std::optional<std::vector<std::pair<va_t, std::string>>>
detectFunctions(BinaryImage &Img, const std::function<bool()> &Cancelled) {
  Decoder Dec;
  if (!Dec.init(Img))
    throw std::runtime_error("failed to initialize a decoder for the image");
  if (!Cancelled)
    return FuncDetector().detect(Img, Dec);
  return FuncDetector().detect(Img, Dec, Cancelled);
}

std::vector<std::pair<va_t, std::string>> imageFunctions(
    const BinaryImage &Img,
    std::optional<std::vector<std::pair<va_t, std::string>>> Discovered) {
  const std::optional<va_t> Main = findProgramMain(Img);
  std::set<va_t> Refuted;
  if (Discovered)
    Refuted = refutedBoundaryGuesses(Img, *Discovered);
  const std::vector<const Symbol *> Symbols = Img.getFunctionSymbols();
  std::vector<std::pair<va_t, std::string>> Functions;
  Functions.reserve(Symbols.size() + (Discovered ? Discovered->size() : 0));
  const FunctionSymbolNames NameOf(Img);
  for (const Symbol *Function : Symbols) {
    if (Refuted.count(Function->Addr))
      continue;
    ListedFunctionName Listed = NameOf(*Function);
    if (Function->Addr == Main && unnamedInImage(Listed.Name, Listed.Origin))
      Listed.Name = kProgramMainName.str();
    Functions.emplace_back(Function->Addr, std::move(Listed.Name));
  }

  if (!Discovered)
    return Functions;

  const size_t Stated = Functions.size();
  std::vector<std::pair<va_t, std::string>> Added;
  forEachUnlistedFunction(
      Functions, *Discovered,
      [](const std::pair<va_t, std::string> &Function) {
        return Function.first;
      },
      [&](std::pair<va_t, std::string> &Function) {
        if (Added.empty() || Added.back().first != Function.first)
          Added.push_back(std::move(Function));
      });
  for (auto &[Entry, Name] : Added) {
    if (Entry == Main &&
        unnamedInImage(Name, recoveredFunctionNameOrigins(
                                 Img, {{Entry, llvm::StringRef(Name)}})
                                 .at(Entry)))
      Name = kProgramMainName.str();
    Functions.emplace_back(Entry, std::move(Name));
  }
  std::inplace_merge(Functions.begin(), Functions.begin() + Stated,
                     Functions.end(), [](const auto &Left, const auto &Right) {
                       return Left.first < Right.first;
                     });
  return Functions;
}

} // namespace neverd::sdk

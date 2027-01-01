//===- NeverDCLIHelp.h - Concise top-level command help ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Show NeverD's commands and options in top-level help while leaving LLVM
/// options available through the hidden-help commands.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERDCLIHELP_H
#define NEVERD_TOOLS_NEVERDCLIHELP_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/CommandLine.h"

namespace neverd::cli {

inline void configureTopLevelHelp(int Argc, const char *const *Argv,
                                  llvm::ArrayRef<llvm::cl::Option *> Options) {
  namespace cl = llvm::cl;
  if (Argc < 2)
    return;
  if (Argv[1][0] != '-') {
    for (const auto *Sub : cl::getRegisteredSubcommands())
      if (!Sub->getName().empty() && Sub->getName() == Argv[1])
        return;
  }

  bool ShowHelp = false;
  for (int I = 1; I < Argc; ++I) {
    llvm::StringRef Arg(Argv[I]);
    if (Arg == "--")
      break;
    if (!Arg.consume_front("--") && !Arg.consume_front("-"))
      continue;
    if (Arg == "help-hidden" || Arg == "help-list-hidden" || Arg == "version")
      return;
    if (Arg == "help" || Arg == "h" || Arg == "help-list") {
      ShowHelp = true;
      break;
    }
  }
  if (!ShowHelp)
    return;

  static cl::OptionCategory NeverDCategory("NeverD options");
  for (auto *Option : Options)
    Option->addCategory(NeverDCategory);

  auto &Top = cl::SubCommand::getTopLevel();
  llvm::DenseMap<cl::Option *, cl::OptionHidden> Original;
  for (const auto &Entry : Top.OptionsMap)
    Original.try_emplace(Entry.second, Entry.second->getOptionHiddenFlag());

  // This also initializes LLVM's lazily registered options, such as --color.
  cl::HideUnrelatedOptions(NeverDCategory);
  for (const auto &Entry : Top.OptionsMap) {
    cl::Option *Option = Entry.second;
    if (Option->getOptionHiddenFlag() != cl::ReallyHidden)
      continue;
    const auto Found = Original.find(Option);
    if (Found == Original.end() || Found->second != cl::ReallyHidden)
      Option->setHiddenFlag(cl::Hidden);
  }
}

} // namespace neverd::cli

#endif // NEVERD_TOOLS_NEVERDCLIHELP_H

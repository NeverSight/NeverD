//===- NeverDCmdSigmaker.cpp - Generate .pat signatures from libraries ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tool to generate .pat signature files from static libraries (.a / .lib)
/// and object files. The line format, the wildcard rules for relocations,
/// and the naming rule live in neverd::sigs::PatternGenerator; this tool
/// walks archives and reports what each input contributed.
///
/// Usage:
///   neverd sigmaker /path/to/libfoo.a -o foo.pat
///   neverd sigmaker libgcc_eh.a -o eh.pat --tail 65535
///   neverd sigmaker libcmt.lib libcpmt.lib -o vs.pat --machine arm64
///   neverd sigmaker --verify vs.pat winsdk.pat
///
/// The --tail 65535 form states every byte of every function, so a match is
/// agreement over the whole routine rather than over its opening run.  A
/// consumer that acts on the name it gets -- naming an exception personality,
/// say -- asks for that; see SignatureMatcher::isFullyVerified.
///
/// --machine keeps only the objects built for one architecture, so a
/// library directory that also carries another target's objects cannot file
/// them under the wrong signature directory.
///
/// --verify reads .pat files back with the parser the signature loader
/// uses. The loader rejects a whole directory for one bad line, so a
/// generated file is checked this way before it is published.
///
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"

#include "neverd/sigs/PatternGenerator.h"
#include "neverd/sigs/PatternParser.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>

using namespace llvm;
using namespace llvm::object;
using namespace neverd::sigs;

namespace {

struct InputStats {
  unsigned Objects = 0;
  unsigned OtherMachine = 0;
  unsigned NotObjects = 0;
  unsigned Unreadable = 0;
  PatternGeneratorStats Patterns;
};

/// Calls \p Visit with each object \p Path holds: the file itself, or every
/// member of an archive.  Members that are no object, or that LLVM cannot
/// read, are counted in \p Stats.
bool forEachObject(StringRef Path, InputStats &Stats,
                   function_ref<void(const ObjectFile &)> Visit) {
  auto BufOrErr = MemoryBuffer::getFile(Path);
  if (!BufOrErr) {
    WithColor::error() << "cannot open: " << Path << "\n";
    return false;
  }
  MemoryBufferRef MemRef = (*BufOrErr)->getMemBufferRef();

  if (identify_magic(MemRef.getBuffer()) != file_magic::archive) {
    auto ObjOrErr = ObjectFile::createObjectFile(MemRef);
    if (!ObjOrErr) {
      WithColor::error() << "not a valid object/archive: " << Path << ": "
                         << toString(ObjOrErr.takeError()) << "\n";
      return false;
    }
    Visit(**ObjOrErr);
    return true;
  }

  auto ArchOrErr = Archive::create(MemRef);
  if (!ArchOrErr) {
    WithColor::error() << "invalid archive: " << Path << ": "
                       << toString(ArchOrErr.takeError()) << "\n";
    return false;
  }

  Error Err = Error::success();
  for (auto &Child : (*ArchOrErr)->children(Err)) {
    auto BinOrErr = Child.getAsBinary();
    if (!BinOrErr) {
      // LLVM cannot read every member kind; an MSVC /GL object carries
      // compiler IR rather than machine code and is one of them.
      consumeError(BinOrErr.takeError());
      ++Stats.Unreadable;
      continue;
    }
    if (auto *Obj = dyn_cast<ObjectFile>(BinOrErr->get()))
      Visit(*Obj);
    else
      ++Stats.NotObjects; // import-library members and the like: no code
  }
  if (Err) {
    WithColor::error() << "invalid archive: " << Path << ": "
                       << toString(std::move(Err)) << "\n";
    return false;
  }
  return true;
}

int verifyPatterns() {
  int Status = 0;
  for (const std::string &Path : neverd::cli::SigmakerInputs) {
    auto ModulesOrErr = PatternParser::parseFile(Path);
    if (!ModulesOrErr) {
      WithColor::error() << Path << ": " << toString(ModulesOrErr.takeError())
                         << "\n";
      Status = 1;
      continue;
    }
    outs() << Path << ": " << ModulesOrErr->size() << " modules\n";
  }
  return Status;
}

} // anonymous namespace

int neverd::cli::runSigmaker() {
  if (unsigned(SigmakerContextual) + unsigned(SigmakerCallerContext) +
          unsigned(SigmakerCollisionEvidence) +
          unsigned(SigmakerVTableEvidence) +
          unsigned(SigmakerRuntimePointerEvidence) +
          unsigned(SigmakerCodeLayoutEvidence) >
      1) {
    WithColor::error()
        << "--contextual, --caller-context, --collision-evidence and "
           "--vtable-evidence, --runtime-pointer-evidence and "
           "--code-layout-evidence "
           "are separate outputs\n";
    return 1;
  }
  if ((SigmakerVTableEvidence || SigmakerRuntimePointerEvidence ||
       SigmakerCodeLayoutEvidence) &&
      (SigmakerReferences || SigmakerDataReferences || SigmakerVerify)) {
    WithColor::error()
        << "metadata evidence is a separate offline output mode\n";
    return 1;
  }
  if (!SigmakerEvidenceSymbols.empty() && !SigmakerRuntimePointerEvidence) {
    WithColor::error()
        << "--evidence-symbol requires --runtime-pointer-evidence\n";
    return 1;
  }
  if (SigmakerVerify)
    return verifyPatterns();
  if (!SigmakerLocalDataAnchors.empty() && !SigmakerDataReferences) {
    WithColor::error() << "--local-data-anchor requires --data-references\n";
    return 1;
  }
  if (SigmakerLocalDataLayout && SigmakerLocalDataAnchors.empty()) {
    WithColor::error() << "--local-data-layout requires --local-data-anchor\n";
    return 1;
  }
  if (SigmakerDataReferences && !SigmakerContextual && !SigmakerCallerContext &&
      !SigmakerCollisionEvidence) {
    WithColor::error() << "--data-references requires --contextual, "
                          "--caller-context or --collision-evidence\n";
    return 1;
  }

  if (OutputFile.empty()) {
    WithColor::error() << "no output file; pass -o <file.pat>\n";
    return 1;
  }

  std::optional<TargetMachine> Required;
  if (!SigmakerMachine.empty()) {
    Required = parseTargetMachine(SigmakerMachine);
    if (!Required) {
      WithColor::error() << "unknown --machine '" << SigmakerMachine
                         << "'; expected one of " << SigmakerMachineNames
                         << "\n";
      return 1;
    }
  }

  PatternGeneratorOptions Opts;
  Opts.LeadingLen = SigmakerLeadingLen;
  Opts.MinFuncSize = SigmakerMinFuncSize;
  Opts.TailLen = SigmakerTailLen;
  Opts.EmitReferences = SigmakerReferences || SigmakerContextual ||
                        SigmakerCallerContext || SigmakerCollisionEvidence;
  Opts.RequireReferences = SigmakerContextual;
  Opts.RequireCaller = SigmakerCallerContext;
  Opts.CollisionEvidence = SigmakerCollisionEvidence;
  Opts.EmitDataReferences = SigmakerDataReferences;
  Opts.LocalDataAnchors.assign(SigmakerLocalDataAnchors.begin(),
                               SigmakerLocalDataAnchors.end());
  Opts.EmitLocalDataLayout = SigmakerLocalDataLayout;

  auto ForMachine = [&](const ObjectFile &Obj) {
    return !Required || isObjectForMachine(Obj, *Required);
  };
  if (Opts.EmitReferences) {
    // A COFF link resolves a symbol no object defines to the alternate name
    // an `/alternatename` directive of any object it includes gives it, so
    // the directives of every input count before any reference is stated.
    InputStats Uncounted;
    for (const std::string &Path : SigmakerInputs)
      if (!forEachObject(Path, Uncounted, [&](const ObjectFile &Obj) {
            if (ForMachine(Obj))
              collectAlternateNames(Obj, Opts.AlternateNames);
          }))
        return 1;
  }

  InputStats Stats;
  VTableEvidenceStats Tables;
  RuntimePointerEvidenceStats Pointers;
  CodeLayoutEvidenceStats Layouts;
  auto Write = [&](raw_ostream &OS) {
    bool EvidenceFailed = false;
    for (const std::string &Path : SigmakerInputs)
      if (!forEachObject(Path, Stats, [&](const ObjectFile &Obj) {
            if (!ForMachine(Obj)) {
              ++Stats.OtherMachine;
              return;
            }
            ++Stats.Objects;
            if (SigmakerCodeLayoutEvidence) {
              auto Result = generateCodeLayoutEvidence(Obj, OS);
              if (!Result) {
                WithColor::error() << toString(Result.takeError()) << "\n";
                EvidenceFailed = true;
              } else {
                Layouts.Complete += Result->Complete;
                Layouts.Incomplete += Result->Incomplete;
              }
            } else if (SigmakerRuntimePointerEvidence) {
              auto Result = generateRuntimePointerEvidence(
                  Obj, SigmakerEvidenceSymbols, OS);
              if (!Result) {
                WithColor::error() << toString(Result.takeError()) << "\n";
                EvidenceFailed = true;
              } else {
                Pointers.Complete += Result->Complete;
                Pointers.Incomplete += Result->Incomplete;
              }
            } else if (SigmakerVTableEvidence) {
              auto Result = generateVTableEvidence(Obj, OS);
              if (!Result) {
                WithColor::error() << toString(Result.takeError()) << "\n";
                EvidenceFailed = true;
              } else {
                Tables.Complete += Result->Complete;
                Tables.Incomplete += Result->Incomplete;
              }
            } else {
              Stats.Patterns += generatePatterns(Obj, Opts, OS);
            }
          }))
        return false;

    return !EvidenceFailed;
  };
  if (!writeCommandOutput(OutputFile, Write))
    return 1;

  for (const auto &[Mach, Type] : Stats.Patterns.UnsupportedCOFFRelocations)
    WithColor::warning() << "functions with COFF relocation type "
                         << format_hex(Type, 6) << " (machine "
                         << format_hex(Mach, 6)
                         << ") were left out: its width is unknown\n";
  for (const auto &[Mach, Type] : Stats.Patterns.UnsupportedELFRelocations)
    WithColor::warning() << "functions with ELF relocation type " << Type
                         << " (machine " << Mach
                         << ") were left out: the bytes it may change are "
                            "unknown\n";
  for (const auto &[CPU, Type] : Stats.Patterns.UnsupportedMachORelocations)
    WithColor::warning() << "functions with Mach-O relocation type " << Type
                         << " (CPU type " << format_hex(CPU, 10)
                         << ") were left out: the bytes it may change are "
                            "unknown\n";
  for (const auto &[CPU, Kind] : Stats.Patterns.UnsupportedMachOHints)
    WithColor::warning() << "functions with Mach-O linker optimization hint "
                            "kind "
                         << Kind << " (CPU type " << format_hex(CPU, 10)
                         << ") were left out: the bytes it lets the linker "
                            "change are unknown\n";
  if (Stats.Patterns.UnreadableHints)
    WithColor::warning() << "the functions of "
                         << Stats.Patterns.UnreadableHints
                         << " Mach-O objects were left out: their linker "
                            "optimization hints cannot be read\n";

  raw_ostream &Summary = OutputFile == "-" ? errs() : outs();
  if (!SigmakerLibName.empty())
    Summary << SigmakerLibName << ": ";
  if (SigmakerCodeLayoutEvidence)
    Summary << "Generated " << Layouts.Complete << " complete and "
            << Layouts.Incomplete << " incomplete code layouts → ";
  else if (SigmakerRuntimePointerEvidence)
    Summary << "Generated " << Pointers.Complete << " complete and "
            << Pointers.Incomplete << " incomplete runtime declarations → ";
  else if (SigmakerVTableEvidence)
    Summary << "Generated " << Tables.Complete << " complete and "
            << Tables.Incomplete << " incomplete table declarations → ";
  else
    Summary << "Generated " << Stats.Patterns.Functions << " signatures → ";
  Summary << OutputFile << " (" << Stats.Objects << " objects";
  if (Stats.OtherMachine)
    Summary << ", " << Stats.OtherMachine << " for another machine skipped";
  if (Stats.NotObjects)
    Summary << ", " << Stats.NotObjects << " non-object members";
  if (Stats.Unreadable)
    Summary << ", " << Stats.Unreadable << " unreadable members";
  if (Stats.Patterns.TooSmall)
    Summary << ", " << Stats.Patterns.TooSmall << " functions below --min-size";
  if (Stats.Patterns.TooWeak)
    Summary << ", " << Stats.Patterns.TooWeak
            << " functions stating too few exact bytes";
  if (Stats.Patterns.UnsupportedRelocation)
    Summary << ", " << Stats.Patterns.UnsupportedRelocation
            << " functions with unsupported relocations";
  if (Stats.Patterns.UnsupportedHint)
    Summary << ", " << Stats.Patterns.UnsupportedHint
            << " functions with unsupported linker optimization hints";
  if (Stats.Patterns.Synthesized)
    Summary << ", " << Stats.Patterns.Synthesized
            << " compiler-synthesized routines left unnamed";
  Summary << ")\n";
  return 0;
}

//===- NeverDCmdNE.cpp - The structure of a 16-bit NE module --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// `neverd ne` lists what an NE module's tables say: its segments, the
/// relocations each segment's bytes take, its entry points and their names,
/// the modules it imports from, and its resources, with any part the format
/// does not allow and why.  With --code it lists the 16-bit code too, as
/// NECode decodes it. With --c it writes a selected AX result instead.
//===----------------------------------------------------------------------===//

#include "../NeverDCLI.h"

#include "neverd/loader/NE/NECode.h"
#include "neverd/loader/NE/NEModule.h"
#include "neverd/pipeline/NERecovery.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

using namespace llvm;

namespace neverd::cli {
namespace {

/// A name of the module's, whose bytes follow no code page the module
/// states: printable ASCII as it is, any other byte escaped.
std::string printable(StringRef Bytes) {
  std::string Text;
  for (const unsigned char C : Bytes)
    if (C >= 0x20 && C < 0x7F && C != '\\')
      Text += static_cast<char>(C);
    else
      Text += formatv("\\x{0:X-2}", static_cast<unsigned>(C)).str();
  return Text;
}

std::string address(unsigned Segment, unsigned Offset) {
  return formatv("{0}:{1:X-4}", Segment, Offset).str();
}

/// Module \p Index (1-based) of the module reference table, or a number
/// where the table has none.
std::string moduleName(const ne::Module &Module, unsigned Index) {
  if (Index && Index <= Module.ModuleReferences.size())
    return printable(Module.ModuleReferences[Index - 1]);
  return formatv("module {0}", Index).str();
}

std::string sourceName(ne::SourceType Source) {
  const StringRef Name = ne::sourceTypeName(Source);
  return Name.empty()
             ? formatv("value of type {0:X-2}", static_cast<unsigned>(Source))
                   .str()
             : Name.str();
}

/// Where a relocation points: `KERNEL.@91`, `2:0000`, `entry 4`.
std::string target(const ne::Module &Module, const ne::Relocation &Reloc) {
  switch (Reloc.Target) {
  case ne::TargetKind::Internal:
    return Reloc.MovableEntry ? formatv("entry {0}", *Reloc.MovableEntry).str()
                              : address(Reloc.Segment, Reloc.Offset);
  case ne::TargetKind::ImportOrdinal:
    return moduleName(Module, Reloc.Module) + ".@" +
           std::to_string(Reloc.Ordinal);
  case ne::TargetKind::ImportName:
    return moduleName(Module, Reloc.Module) + "." + printable(Reloc.Name);
  case ne::TargetKind::OSFixup:
    return formatv("system fixup {0}", Reloc.FixupType).str();
  }
  return {};
}

std::string segmentFlags(const ne::Segment &Seg) {
  std::string Text = Seg.isData() ? "data" : "code";
  const auto Add = [&](bool Set, StringRef Word) {
    if (Set)
      Text += (", " + Word).str();
  };
  Add(Seg.Flags & ne::segment_flags::Movable, "movable");
  Add(Seg.Flags & ne::segment_flags::Shared, "shared");
  Add(Seg.Flags & ne::segment_flags::Preload, "preload");
  Add(Seg.Flags & ne::segment_flags::ExecuteOrReadOnly,
      Seg.isData() ? "read-only" : "execute-only");
  Add(Seg.Flags & ne::segment_flags::Iterated, "iterated");
  // The format's versions read the other bits differently: as they are.
  Text += formatv(", flags 0x{0:X-4}", Seg.Flags).str();
  return Text;
}

std::string resourceType(const ne::ResourceType &Type) {
  if (!Type.Id)
    return printable(Type.Name);
  const StringRef Name = ne::resourceTypeName(*Type.Id);
  return Name.empty() ? formatv("type {0}", *Type.Id).str()
                      : formatv("{0} ({1})", Name, *Type.Id).str();
}

json::Object toJSON(const ne::Module &Module) {
  json::Array Segments;
  for (const ne::Segment &Seg : Module.Segments) {
    json::Array Relocations;
    for (const ne::Relocation &Reloc : Seg.Relocations) {
      json::Array Locations;
      for (const uint16_t Location : Reloc.Locations)
        Locations.push_back(Location);
      json::Object Entry{{"source", sourceName(Reloc.Source)},
                         {"flags", Reloc.Flags},
                         {"additive", Reloc.Additive},
                         {"locations", std::move(Locations)}};
      switch (Reloc.Target) {
      case ne::TargetKind::Internal:
        if (Reloc.MovableEntry)
          Entry["entry"] = *Reloc.MovableEntry;
        else {
          Entry["segment"] = Reloc.Segment;
          Entry["offset"] = Reloc.Offset;
        }
        break;
      case ne::TargetKind::ImportOrdinal:
        Entry["module"] = moduleName(Module, Reloc.Module);
        Entry["ordinal"] = Reloc.Ordinal;
        break;
      case ne::TargetKind::ImportName:
        Entry["module"] = moduleName(Module, Reloc.Module);
        Entry["name"] = printable(Reloc.Name);
        break;
      case ne::TargetKind::OSFixup:
        Entry["system_fixup"] = Reloc.FixupType;
        break;
      }
      if (!Reloc.Problem.empty())
        Entry["problem"] = Reloc.Problem;
      Relocations.push_back(std::move(Entry));
    }
    json::Object Segment{{"file_offset", Seg.FileOffset},
                         {"file_bytes", Seg.FileBytes},
                         {"allocation", Seg.MinAlloc},
                         {"flags", Seg.Flags},
                         {"data", Seg.isData()},
                         {"relocations", std::move(Relocations)}};
    if (!Seg.Problem.empty())
      Segment["problem"] = Seg.Problem;
    Segments.push_back(std::move(Segment));
  }
  json::Array Entries;
  for (const ne::Entry &E : Module.Entries) {
    json::Object Entry{{"ordinal", E.Ordinal},
                       {"offset", E.Offset},
                       {"flags", E.Flags},
                       {"movable", E.Movable},
                       {"exported", bool(E.Flags & ne::entry_flags::Exported)}};
    if (E.Segment)
      Entry["segment"] = *E.Segment;
    else
      Entry["constant"] = true;
    if (!E.Name.empty()) {
      Entry["name"] = printable(E.Name);
      Entry["resident_name"] = E.ResidentName;
    }
    Entries.push_back(std::move(Entry));
  }
  json::Array Unbound;
  for (const ne::UnboundName &Name : Module.UnboundNames)
    Unbound.push_back(json::Object{{"name", printable(Name.Name)},
                                   {"ordinal", Name.Ordinal},
                                   {"resident", Name.Resident}});
  json::Array Modules;
  for (const std::string &Name : Module.ModuleReferences)
    Modules.push_back(printable(Name));
  json::Array Resources;
  for (const ne::ResourceType &Type : Module.Resources) {
    json::Array Items;
    for (const ne::Resource &Res : Type.Resources) {
      json::Object Item{{"file_offset", Res.FileOffset},
                        {"file_bytes", Res.FileBytes},
                        {"flags", Res.Flags}};
      if (Res.Id)
        Item["id"] = *Res.Id;
      else
        Item["name"] = printable(Res.Name);
      Items.push_back(std::move(Item));
    }
    json::Object Entry{{"resources", std::move(Items)}};
    if (Type.Id)
      Entry["id"] = *Type.Id;
    else
      Entry["name"] = printable(Type.Name);
    Resources.push_back(std::move(Entry));
  }
  json::Object Root{
      {"format", "ne"},
      {"name", printable(Module.Name)},
      {"description", printable(Module.Description)},
      {"system", ne::targetSystemName(Module.System)},
      {"library", Module.isLibrary()},
      {"flags", Module.Flags},
      {"linker_version", Module.LinkerVersion},
      {"linker_revision", Module.LinkerRevision},
      {"windows_version", Module.WindowsVersion},
      {"automatic_data_segment", Module.AutoDataSegment},
      {"heap_bytes", Module.HeapBytes},
      {"stack_bytes", Module.StackBytes},
      {"entry_point", json::Object{{"segment", Module.EntrySegment},
                                   {"offset", Module.EntryOffset}}},
      {"initial_stack", json::Object{{"segment", Module.StackSegment},
                                     {"offset", Module.StackOffset}}},
      {"alignment_shift", Module.AlignShift},
      {"segments", std::move(Segments)},
      {"modules", std::move(Modules)},
      {"entries", std::move(Entries)},
      {"unbound_names", std::move(Unbound)},
      {"resources", std::move(Resources)},
      {"code_lifted", false}};
  if (!Module.ResourceProblem.empty())
    Root["resource_problem"] = Module.ResourceProblem;
  return Root;
}

/// Writes the listing as the value of the module's "code" key.  It is
/// streamed: a listing holds one object per instruction.
void writeCode(json::OStream &J, const ne::Module &Module,
               llvm::ArrayRef<uint8_t> File, const ne::CodeListing &Code) {
  J.attributeObject("code", [&] {
    J.attributeArray("roots", [&] {
      for (const ne::CodeRoot &R : Code.Roots)
        J.object([&] {
          J.attribute("kind", ne::rootKindName(R.Kind));
          J.attribute("offset", R.Offset);
          J.attribute("segment", R.Segment);
        });
    });
    J.attributeArray("segments", [&] {
      for (const ne::SegmentCode &S : Code.Segments)
        J.object([&] {
          if (!S.Skipped.empty()) {
            J.attribute("segment", S.Segment);
            J.attribute("skipped", S.Skipped);
            return;
          }
          const ne::Segment &Seg = Module.Segments[S.Segment - 1];
          J.attributeArray("decode_failures", [&] {
            for (const ne::DecodeFailure &F : S.DecodeFailures)
              J.object([&] {
                if (F.Candidate)
                  J.attribute("candidate", true);
                J.attribute("offset", F.Offset);
                J.attribute("why", F.Why);
              });
          });
          J.attributeArray("instructions", [&] {
            for (const ne::CodeInstruction &I : S.Instructions)
              J.object([&] {
                J.attribute("bytes", toHex(File.slice(uint64_t(Seg.FileOffset) +
                                                          I.Offset,
                                                      I.Length),
                                           /*LowerCase=*/true));
                if (I.Candidate)
                  J.attribute("candidate", true);
                J.attributeArray("fixups", [&] {
                  for (const size_t F : I.Fixups)
                    J.object([&] {
                      J.attribute("additive", Seg.Relocations[F].Additive);
                      J.attribute("source",
                                  sourceName(Seg.Relocations[F].Source));
                      J.attribute("target", target(Module, Seg.Relocations[F]));
                    });
                });
                if (I.Inside)
                  J.attribute("inside", *I.Inside);
                J.attribute("length", I.Length);
                J.attribute("mnemonic", I.Mnemonic);
                J.attribute("offset", I.Offset);
                J.attribute("operands", I.Operands);
              });
          });
          J.attributeArray("problems", [&] {
            for (const std::string &P : S.Problems)
              J.value(P);
          });
          J.attributeObject("relocation_locations", [&] {
            J.attribute("candidate", S.LocationsCandidate);
            J.attribute("candidate_conflicting",
                        S.LocationsCandidateConflicting);
            J.attribute("listed", S.LocationsListed);
            J.attribute("unreached", S.LocationsUnreached);
          });
          J.attribute("segment", S.Segment);
        });
    });
  });
}

/// Writes the module's structure, and its listing where there is one, as
/// one JSON object with its keys in order.
void writeJSON(const ne::Module &Module, llvm::ArrayRef<uint8_t> File,
               const ne::CodeListing *Code, raw_ostream &OS) {
  const json::Object Root = toJSON(Module);
  std::vector<const json::Object::value_type *> Keys;
  for (const auto &Entry : Root)
    Keys.push_back(&Entry);
  llvm::sort(Keys,
             [](const auto *A, const auto *B) { return A->first < B->first; });
  json::OStream J(OS, /*IndentSize=*/2);
  J.object([&] {
    bool CodeWritten = Code == nullptr;
    for (const auto *Entry : Keys) {
      if (!CodeWritten && Entry->first.str() > "code") {
        writeCode(J, Module, File, *Code);
        CodeWritten = true;
      }
      J.attribute(Entry->first, Entry->second);
    }
    if (!CodeWritten)
      writeCode(J, Module, File, *Code);
  });
  OS << "\n";
}

void printText(const ne::Module &Module, raw_ostream &OS) {
  OS << "NE module " << printable(Module.Name);
  if (!Module.Description.empty())
    OS << " (" << printable(Module.Description) << ")";
  OS << ": " << (Module.isLibrary() ? "library" : "program") << " for "
     << ne::targetSystemName(Module.System);
  if (Module.WindowsVersion)
    OS << format(" %u.%02u", Module.WindowsVersion >> 8,
                 Module.WindowsVersion & 0xFF);
  OS << "\n";
  OS << formatv("Linker {0}.{1}, flags 0x{2:X-4}, ", Module.LinkerVersion,
                Module.LinkerRevision, Module.Flags);
  if (Module.AutoDataSegment &&
      Module.AutoDataSegment <= Module.Segments.size())
    OS << "automatic data segment " << Module.AutoDataSegment;
  else
    OS << "no automatic data segment";
  OS << formatv(", heap {0:X} and stack {1:X} bytes\n", Module.HeapBytes,
                Module.StackBytes);
  if (Module.EntrySegment)
    OS << "Entry point " << address(Module.EntrySegment, Module.EntryOffset)
       << ", initial stack " << address(Module.StackSegment, Module.StackOffset)
       << "\n";
  OS << "Use --code for the 16-bit listing or --c to recover the AX result "
        "of a supported routine.\n";
  OS << "\nSegments (" << Module.Segments.size() << "):\n";
  for (size_t I = 0; I < Module.Segments.size(); ++I) {
    const ne::Segment &Seg = Module.Segments[I];
    OS << formatv("  {0,3}  file {1:X-8} bytes {2:X-5} allocation {3:X-5}  "
                  "{4}",
                  I + 1, Seg.FileOffset, Seg.FileBytes, Seg.MinAlloc,
                  segmentFlags(Seg));
    if (!Seg.Relocations.empty())
      OS << ", " << Seg.Relocations.size() << " relocations";
    if (!Seg.Problem.empty())
      OS << "  (unread: " << Seg.Problem << ")";
    OS << "\n";
  }
  if (!Module.ModuleReferences.empty()) {
    OS << "\nImports from (" << Module.ModuleReferences.size() << "):";
    for (const std::string &Name : Module.ModuleReferences)
      OS << " " << printable(Name);
    OS << "\n";
  }
  OS << "\nEntry points (" << Module.Entries.size() << "):\n";
  for (const ne::Entry &E : Module.Entries) {
    OS << formatv("  {0,5}  ", E.Ordinal);
    if (E.Segment)
      OS << address(*E.Segment, E.Offset);
    else
      OS << formatv("constant {0:X-4}", E.Offset);
    if (E.Flags & ne::entry_flags::Exported)
      OS << "  exported";
    if (E.Flags & ne::entry_flags::SingleData)
      OS << "  single data";
    if (E.Movable)
      OS << "  movable";
    if (!E.Name.empty())
      OS << "  " << printable(E.Name);
    OS << "\n";
  }
  if (!Module.UnboundNames.empty()) {
    OS << "\nNames of no entry:\n";
    for (const ne::UnboundName &Name : Module.UnboundNames)
      OS << formatv("  {0,5}  ", Name.Ordinal) << printable(Name.Name)
         << (Name.Resident ? "  resident" : "") << "\n";
  }
  for (size_t I = 0; I < Module.Segments.size(); ++I) {
    const ne::Segment &Seg = Module.Segments[I];
    if (Seg.Relocations.empty())
      continue;
    OS << "\nRelocations of segment " << I + 1 << " (" << Seg.Relocations.size()
       << "):\n";
    for (const ne::Relocation &Reloc : Seg.Relocations) {
      OS << "  " << sourceName(Reloc.Source)
         << (Reloc.Additive ? " added to " : " of ") << target(Module, Reloc)
         << " at";
      for (const uint16_t Location : Reloc.Locations)
        OS << formatv(" {0:X-4}", Location);
      if (!Reloc.Problem.empty())
        OS << "  (" << Reloc.Problem << ")";
      OS << "\n";
    }
  }
  if (Module.System == ne::TargetSystem::OS2)
    OS << "\nResources: an OS/2 module's resources are its last segments.\n";
  else if (!Module.ResourceProblem.empty())
    OS << "\nResources unread: " << Module.ResourceProblem << "\n";
  else if (!Module.Resources.empty()) {
    OS << "\nResources:\n";
    for (const ne::ResourceType &Type : Module.Resources) {
      OS << "  " << resourceType(Type) << ":";
      for (const ne::Resource &Res : Type.Resources)
        OS << " " << (Res.Id ? std::to_string(*Res.Id) : printable(Res.Name));
      OS << "\n";
    }
  }
}

void printCode(const ne::Module &Module, llvm::ArrayRef<uint8_t> File,
               const ne::CodeListing &Code, raw_ostream &OS) {
  OS << "\nCode, decoded from " << Code.Roots.size() << " roots:";
  for (const ne::CodeRoot &R : Code.Roots)
    OS << " " << address(R.Segment, R.Offset) << " ("
       << ne::rootKindName(R.Kind) << ")";
  OS << "\n";
  for (const ne::SegmentCode &S : Code.Segments) {
    if (!S.Skipped.empty()) {
      OS << "\nSegment " << S.Segment << " is not listed: " << S.Skipped
         << "\n";
      continue;
    }
    const ne::Segment &Seg = Module.Segments[S.Segment - 1];
    OS << "\nCode of segment " << S.Segment << " (" << S.Instructions.size()
       << " instructions; relocation locations: " << S.LocationsListed
       << " in listed code, " << S.LocationsCandidate << " in candidate code ("
       << S.LocationsCandidateConflicting << " where the code cannot hold it), "
       << S.LocationsUnreached << " unreached):\n";
    for (const ne::CodeInstruction &I : S.Instructions) {
      const std::string Bytes = toHex(
          File.slice(uint64_t(Seg.FileOffset) + I.Offset, I.Length), true);
      OS << (I.Candidate ? "? " : "  ") << address(S.Segment, I.Offset) << "  "
         << left_justify(Bytes, 14) << "  " << left_justify(I.Mnemonic, 7)
         << " " << I.Operands;
      for (const size_t F : I.Fixups)
        OS << "  ; " << sourceName(Seg.Relocations[F].Source)
           << (Seg.Relocations[F].Additive ? " added to " : " of ")
           << target(Module, Seg.Relocations[F]);
      if (I.Inside)
        OS << "  ; inside the instruction at " << address(S.Segment, *I.Inside);
      OS << "\n";
    }
    for (const ne::DecodeFailure &F : S.DecodeFailures)
      OS << (F.Candidate ? "? " : "  ") << address(S.Segment, F.Offset) << "  ("
         << F.Why << ")\n";
    for (const std::string &P : S.Problems)
      OS << "  problem: " << P << "\n";
  }
}

} // namespace

int runNEModule() {
  if (NEWordC && (NECode || JsonOutput)) {
    WithColor::error() << "--c writes C source and cannot be combined with "
                          "--code or --json\n";
    return 1;
  }
  std::optional<uint16_t> Ordinal;
  if (NEOrdinal.getNumOccurrences()) {
    if (!NEWordC || !NEOrdinal || NEOrdinal > UINT16_MAX) {
      WithColor::error() << "--ordinal requires --c and a positive 16-bit "
                            "entry number\n";
      return 1;
    }
    Ordinal = static_cast<uint16_t>(NEOrdinal);
  }
  auto Buffer = MemoryBuffer::getFile(InputFile, /*IsText=*/false,
                                      /*RequiresNullTerminator=*/false);
  if (!Buffer) {
    WithColor::error() << InputFile << ": " << Buffer.getError().message()
                       << "\n";
    return 1;
  }
  const auto Bytes = arrayRefFromStringRef((*Buffer)->getBuffer());
  if (!ne::hasNEHeader(Bytes)) {
    WithColor::error() << InputFile << " is not an NE module\n";
    return 1;
  }
  if (NEWordC) {
    auto Source = recoverNEWordSource(Bytes, Ordinal);
    if (!Source) {
      WithColor::error() << InputFile << ": " << toString(Source.takeError())
                         << "\n";
      return 1;
    }
    outs() << *Source;
    return 0;
  }
  auto Module = ne::parseModule(Bytes);
  if (!Module) {
    WithColor::error() << InputFile << ": " << toString(Module.takeError())
                       << "\n";
    return 1;
  }
  std::optional<ne::CodeListing> Code;
  if (NECode) {
    auto Listed = ne::listCode(*Module, Bytes);
    if (!Listed) {
      WithColor::error() << InputFile << ": " << toString(Listed.takeError())
                         << "\n";
      return 1;
    }
    Code = std::move(*Listed);
  }
  if (JsonOutput)
    writeJSON(*Module, Bytes, Code ? &*Code : nullptr, outs());
  else {
    printText(*Module, outs());
    if (Code)
      printCode(*Module, Bytes, *Code, outs());
  }
  return 0;
}

} // namespace neverd::cli

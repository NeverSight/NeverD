//===- NERecovery.cpp - AX results of 16-bit NE entries ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Select a stated NE entry and project its register and stack word inputs
/// through the shared source pipeline. No native image is published.
//===----------------------------------------------------------------------===//

#include "neverd/pipeline/NERecovery.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/lift/X86/X86NEWord.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/NE/NECode.h"
#include "neverd/loader/NE/NEModule.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include <map>
#include <utility>
#include <vector>

namespace neverd {

llvm::Expected<std::string>
recoverNEWordSource(llvm::ArrayRef<uint8_t> File,
                    std::optional<uint16_t> Ordinal) {
  auto M = ne::parseModule(File);
  if (!M)
    return M.takeError();
  if (M->System != ne::TargetSystem::Windows &&
      M->System != ne::TargetSystem::OS2)
    return llvm::createStringError(
        llvm::inconvertibleErrorCode(),
        "NE word recovery requires a Windows or OS/2 module");
  unsigned Segment = M->EntrySegment;
  uint16_t Start = M->EntryOffset;
  if (Ordinal) {
    const auto E = llvm::find_if(M->Entries, [&](const ne::Entry &Entry) {
      return Entry.Ordinal == *Ordinal;
    });
    if (E == M->Entries.end() || !(E->Flags & ne::entry_flags::Exported) ||
        !E->Segment)
      return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                     "NE ordinal %u has no exported code entry",
                                     unsigned(*Ordinal));
    Segment = *E->Segment;
    Start = E->Offset;
  }
  if (!Segment || Segment > M->Segments.size())
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "NE entry has no code segment");
  auto Listing = ne::listCode(*M, File);
  if (!Listing)
    return Listing.takeError();
  auto Routine = ne::lowerWordRoutine(
      M->Segments[Segment - 1], Listing->Segments[Segment - 1], File, Start);
  if (!Routine)
    return Routine.takeError();

  const LowFunc &Low = Routine->Function;
  const auto Carrier = Routine->Signature.Architecture;
  const std::map<va_t, SourceFunctionTypeHint> Hints{
      {Low.Entry, Routine->Signature}};
  const std::map<va_t, std::string> Names{{Low.Entry, Low.Name}};
  LowToMedConverter Converter;
  Converter.setSourceCallHintsEnabled(true);
  Converter.setSourceEntryTypeHints(&Hints);
  auto Med = Converter.convert(Low, Carrier);
  Med.SourceTypeHint = Routine->Signature;
  inferMedTypes(Med, Carrier);
  recoverCallAbi(Med, Carrier, Names);
  MedToHighConverter High;
  High.setFuncNames(&Names);
  std::vector<HighFunc> Functions;
  Functions.push_back(High.convert(Med, Carrier));
  BinaryImage Image;
  Image.Arch = Carrier;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Image.addSymbol(Low.Name, Low.Entry, Low.OriginalSize, true);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.PortableCarrier = true;
  std::string Result;
  llvm::raw_string_ostream OS(Result);
  OS << "/* NE " << Segment << ":" << llvm::format_hex_no_prefix(Start, 4)
     << "  AX on normal " << (Routine->FarReturn ? "far" : "near")
     << " return, popping " << Routine->ParameterPopBytes
     << " argument bytes.\n"
     << " * Inputs name entry registers and words at SS:[SP + decimal bytes].\n"
     << " * Assumes a valid, non-wrapping stack. Other registers and flags are "
        "not outputs. */\n";
  if (!HighCEmitter().emit(Functions, OS, Options))
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "NE word routine could not be emitted as C");
  OS.flush();
  return Result;
}

} // namespace neverd

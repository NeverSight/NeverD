//===- BinaryLoading.cpp - Binary format auto-detection -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Implements binary format detection and loading via the Loader factory.
///
//===----------------------------------------------------------------------===//

#include "neverd/support/BinaryLoading.h"

#include "neverd/loader/Apple/Img4.h"
#include "neverd/loader/Archive/StaticLibraryLoader.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ESP/ESPAppImage.h"
#include "neverd/loader/ESP/ESPImageLoader.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/MachO/DyldCacheLoad.h"
#include "neverd/loader/MachO/MachOLoader.h"
#include "neverd/loader/ObjectFileUtils.h"
#include "neverd/loader/PSX/PSXDisc.h"
#include "neverd/loader/PSX/PSXExecutable.h"
#include "neverd/loader/PSX/PSXLoader.h"
#include "neverd/loader/RPX/RPXLoader.h"
#include "neverd/loader/RPX/RPXModule.h"
#include "neverd/loader/Vita/VitaLoader.h"
#include "neverd/loader/Vita/VitaModule.h"
#include "neverd/loader/XBE/XBELoader.h"
#include "neverd/loader/XBE/XBEModule.h"
#include "neverd/loader/XBE/XboxDisc.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/TextEncoding.h"

#include "llvm/Support/Error.h"

#include <system_error>

using namespace llvm;

namespace neverd {

void normalizeBinaryMetadata(BinaryImage &Img) {
  auto Normalize = [](std::string &Text) { escapeInvalidUTF8InPlace(Text); };

  for (auto &Seg : Img.Segments)
    Normalize(Seg.Name);
  for (auto &Sec : Img.Sections) {
    Normalize(Sec.Name);
    Normalize(Sec.SegmentName);
  }
  for (auto &Imp : Img.Imports) {
    Normalize(Imp.Module);
    Normalize(Imp.Name);
  }
  for (auto &Exp : Img.Exports)
    Normalize(Exp.Name);
  for (auto &Sym : Img.Symbols)
    Normalize(Sym.Name);
  for (auto &Rel : Img.Relocations) {
    Normalize(Rel.SymbolName);
    Normalize(Rel.SectionName);
  }
  for (auto &[Address, Name] : Img.ImportPtrSlots) {
    (void)Address;
    Normalize(Name);
  }
  for (auto &[Address, Slot] : Img.ImportStorageSlots) {
    (void)Address;
    Normalize(Slot.Name);
  }
  for (auto &[Address, Binding] : Img.DyldBindSlots) {
    (void)Address;
    Normalize(Binding.Name);
  }

  Normalize(Img.DynInfo.SOName);
  for (auto &Name : Img.DynInfo.NeededLibs)
    Normalize(Name);
  for (auto &Path : Img.DynInfo.RPaths)
    Normalize(Path);
  Normalize(Img.DynInfo.PDBPath);
  Normalize(Img.DynInfo.UUID);
  Normalize(Img.DynInfo.MinOSVersion);

  for (auto &Diagnostic : Img.ExceptionMetadata.Diagnostics)
    Normalize(Diagnostic);
  for (auto &Function : Img.ExceptionMetadata.Functions) {
    Normalize(Function.PersonalityName);
    for (auto &Diagnostic : Function.Diagnostics)
      Normalize(Diagnostic);
  }
}

namespace {
void setARMFunctionModes(Loader &Target, const BinaryLoadOptions &Opts) {
  auto Modes = Opts.ARMFunctionModes;
  // Explicit caller assertions take precedence over saved project choices.
  Modes.insert(Opts.Choice.ARMFunctionModes.begin(),
               Opts.Choice.ARMFunctionModes.end());
  Target.setARMFunctionModes(std::move(Modes));
}

/// Have \p Target read the member \p Member of a static library, or the
/// image it names of a Mach-O file set; a member chosen for a file of any
/// other format refuses the load.
Error chooseArchiveMember(Loader &Target, const archive::MemberChoice &Member) {
  if (auto *Library = dynamic_cast<archive::StaticLibraryLoader *>(&Target)) {
    Library->setMember(Member);
    return Error::success();
  }
  if (auto *MachO = dynamic_cast<MachOLoader *>(&Target)) {
    MachO->setMember(Member);
    return Error::success();
  }
  // An Image4 payload is a kernel collection's file set.
  if (auto *Payload = dynamic_cast<img4::Img4Loader *>(&Target)) {
    Payload->setMember(Member);
    return Error::success();
  }
  if (Member.empty())
    return Error::success();
  return createStringError(inconvertibleErrorCode(),
                           "a member is chosen, but the file is no static "
                           "library or Mach-O file set");
}

Error checkLoadedOptions(const BinaryImage &Img,
                         const BinaryLoadOptions &Opts) {
  // Bytecode loaders have no ARM mode map to validate.
  if (Img.Arch != Arch::ARM &&
      (!Opts.Choice.ARMFunctionModes.empty() || !Opts.ARMFunctionModes.empty()))
    return createStringError(
        "ARM function mode hints require a 32-bit ARM image");
  // An object file's relocations name its symbols.
  if (Opts.ReadStaticSymbols || !Img.IsRelocatable)
    return Error::success();
  return make_error<StringError>(
      "an object file cannot be read without its symbol table, which its "
      "relocations name",
      inconvertibleErrorCode());
}
} // namespace

Expected<BinaryImage> loadBinary(const std::filesystem::path &Path,
                                 const BinaryLoadOptions &Opts) try {
  Opts.Progress.report("identify", 0, 1);
  if (!Opts.Choice.ProcessorPlugin.empty())
    return createStringError(inconvertibleErrorCode(),
                             "processor plugins require a registered session");
  std::unique_ptr<Loader> TheLoader;
  if (!Opts.Choice.MachOSharedCacheImage.empty()) {
    // A cache's image is no slice of a universal file.
    if ((Opts.Choice.Format != BinaryFormat::Unknown &&
         Opts.Choice.Format != BinaryFormat::MachO) ||
        !Opts.Choice.MachOSlice.empty())
      return createStringError(inconvertibleErrorCode(),
                               macho_loader::cache_load::kChoiceInvalid);
    TheLoader =
        std::make_unique<MachOLoader>(Opts.Choice.MachOSharedCacheImage);
  } else
    switch (Opts.Choice.Format) {
    case BinaryFormat::Unknown:
      TheLoader = Loader::create(Path);
      if (!TheLoader)
        return make_error<StringError>(Loader::describeRefusal(Path),
                                       inconvertibleErrorCode());
      break;
    case BinaryFormat::Raw:
      TheLoader = std::make_unique<RawLoader>(Opts.Choice.Raw);
      break;
    default:
      TheLoader = Loader::create(Opts.Choice.Format);
      break;
    }
  if (!TheLoader)
    return make_error<StringError>("no loader reads the chosen format",
                                   inconvertibleErrorCode());
  if (!Opts.OnlyFunctionEntries.empty())
    TheLoader->restrictFunctions(Opts.OnlyFunctionEntries);
  setARMFunctionModes(*TheLoader, Opts);
  TheLoader->setReadsStaticSymbols(Opts.ReadStaticSymbols);
  TheLoader->setDigestsInput(Opts.DigestInput);
  TheLoader->setUniversalSlice(Opts.Choice.MachOSlice);
  TheLoader->setHybridView(Opts.Choice.HybridView);
  if (Error E = chooseArchiveMember(*TheLoader, Opts.Choice.ArchiveMember))
    return std::move(E);
  Opts.Progress.report("identify", 1, 1);
  auto ImgOrErr = TheLoader->loadWithProgress(Path, Opts.Progress);
  if (!ImgOrErr)
    return ImgOrErr.takeError();
  if (!Opts.Choice.MachOSlice.empty() &&
      ImgOrErr->Format != BinaryFormat::MachO)
    return make_error<StringError>(
        "a slice is chosen, but the file is no universal Mach-O file",
        inconvertibleErrorCode());
  if (!Opts.Choice.HybridView.empty() && !ImgOrErr->HybridMachine)
    return make_error<StringError>(
        "a view is chosen, but the file is no hybrid PE image",
        inconvertibleErrorCode());
  if (Error E = checkLoadedOptions(*ImgOrErr, Opts))
    return std::move(E);
  Opts.Progress.report("metadata", 0, 1);
  normalizeBinaryMetadata(*ImgOrErr);
  ImgOrErr->numberSharedFunctionNames();
  Opts.Progress.report("metadata", 1, 1);
  return std::move(*ImgOrErr);
} catch (const LoadCancelled &) {
  return make_error<StringError>(
      LoadCancelled::Message,
      std::make_error_code(std::errc::operation_canceled));
}

Expected<BinaryImage> loadBinaryBuffer(llvm::MemoryBufferRef Buffer,
                                       const BinaryLoadOptions &Opts) try {
  Opts.Progress.report("identify", 0, 1);
  if (!Opts.Choice.MachOSharedCacheImage.empty())
    return createStringError(inconvertibleErrorCode(),
                             macho_loader::cache_load::kBufferUnavailable);
  if (Opts.Choice.Format != BinaryFormat::Unknown ||
      !Opts.Choice.ProcessorPlugin.empty())
    return make_error<StringError>(
        "native buffer does not accept a loader choice",
        inconvertibleErrorCode());
  const auto Magic = llvm::identify_magic(Buffer.getBuffer());
  const bool Universal = Magic == llvm::file_magic::macho_universal_binary;
  if (Universal && Opts.Choice.MachOSlice.empty())
    return make_error<StringError>(
        "native buffer requires a selected Mach-O slice",
        inconvertibleErrorCode());
  if (!Universal && !Opts.Choice.MachOSlice.empty())
    return make_error<StringError>(
        "a slice is chosen, but the buffer is no universal Mach-O file",
        inconvertibleErrorCode());
  std::unique_ptr<Loader> TheLoader;
  if (LinuxBootLoader::recognizes(
          llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<LinuxBootLoader>();
  else if (xbe::hasXBEHeader(llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<XBELoader>();
  else if (psx::hasPSXHeader(llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<PSXLoader>();
  else if (psx::hasPlayStationDisc(
               llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<psx::PSXDiscLoader>();
  else if (xbe::hasXboxDisc(llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<xbe::XboxDiscLoader>();
  else if (rpx::hasRPXHeader(llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<RPXLoader>();
  else if (vita::hasVitaHeader(llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<VitaLoader>();
  else if (esp::isAppImage(llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<ESPImageLoader>();
  else if (img4::isImg4(llvm::arrayRefFromStringRef(Buffer.getBuffer())))
    TheLoader = std::make_unique<img4::Img4Loader>();
  else if (archive::hasArchiveMagic(Buffer.getBuffer()))
    TheLoader = std::make_unique<archive::StaticLibraryLoader>();
  else
    TheLoader =
        RawLoader::detect(llvm::arrayRefFromStringRef(Buffer.getBuffer()));
  if (!TheLoader)
    TheLoader = Loader::create(magicToFormat(Magic));
  if (!TheLoader)
    return make_error<StringError>("unknown native buffer format",
                                   inconvertibleErrorCode());
  TheLoader->restrictFunctions(Opts.OnlyFunctionEntries);
  setARMFunctionModes(*TheLoader, Opts);
  TheLoader->setReadsStaticSymbols(Opts.ReadStaticSymbols);
  TheLoader->setDigestsInput(Opts.DigestInput);
  TheLoader->setUniversalSlice(Opts.Choice.MachOSlice);
  TheLoader->setHybridView(Opts.Choice.HybridView);
  if (Error E = chooseArchiveMember(*TheLoader, Opts.Choice.ArchiveMember))
    return std::move(E);
  Opts.Progress.report("identify", 1, 1);
  auto Image = TheLoader->loadBufferWithProgress(Buffer, Opts.Progress);
  if (!Image)
    return Image.takeError();
  if (!Opts.Choice.HybridView.empty() && !Image->HybridMachine)
    return make_error<StringError>(
        "a view is chosen, but the buffer is no hybrid PE image",
        inconvertibleErrorCode());
  if (Error E = checkLoadedOptions(*Image, Opts))
    return std::move(E);
  Opts.Progress.report("metadata", 0, 1);
  normalizeBinaryMetadata(*Image);
  Image->numberSharedFunctionNames();
  Opts.Progress.report("metadata", 1, 1);
  return std::move(*Image);
} catch (const LoadCancelled &) {
  return make_error<StringError>(
      LoadCancelled::Message,
      std::make_error_code(std::errc::operation_canceled));
}

} // namespace neverd

//===- PSXDisc.cpp - PlayStation disc images ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Find a PlayStation disc's boot file as the console's BIOS does: the
/// SYSTEM.CNF of the volume's root names it on its BOOT line, or on its
/// BOOT2 line on a PlayStation 2 disc, by a path on the drive "cdrom:" or
/// "cdrom0:"; a PlayStation disc without that file boots PSX.EXE.
//===----------------------------------------------------------------------===//

#include "neverd/loader/PSX/PSXDisc.h"

#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/ISO/ISO9660.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/PSX/PSXExecutable.h"
#include "neverd/loader/PSX/PSXLoader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/Magic.h"

namespace neverd::psx {
namespace {

constexpr llvm::StringLiteral kSystem = "PLAYSTATION";

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "PlayStation disc: " + Message);
}

// The value of \p Key in SYSTEM.CNF's lines of "KEY = VALUE".
std::optional<std::string> value(llvm::StringRef Config, llvm::StringRef Key) {
  while (!Config.empty()) {
    llvm::StringRef Line;
    std::tie(Line, Config) = Config.split('\n');
    const auto [Name, Value] = Line.split('=');
    if (Line.contains('=') && Name.trim().equals_insensitive(Key))
      return Value.trim().str();
  }
  return std::nullopt;
}

// The path a BOOT line names on the disc, without its drive.
std::optional<std::string> pathOf(llvm::StringRef Boot) {
  for (llvm::StringRef Drive : {"cdrom0:", "cdrom:"})
    if (Boot.starts_with_insensitive(Drive)) {
      llvm::StringRef Path = Boot.drop_front(Drive.size()).ltrim("\\/");
      if (Path.empty())
        return std::nullopt;
      return Path.str();
    }
  return std::nullopt;
}

} // namespace

bool hasPlayStationDisc(llvm::ArrayRef<uint8_t> Bytes) {
  if (!iso9660::hasVolumeDescriptor(Bytes))
    return false;
  llvm::Expected<iso9660::Disc> Disc = iso9660::Disc::open(Bytes);
  if (!Disc) {
    llvm::consumeError(Disc.takeError());
    return false;
  }
  return Disc->system() == kSystem;
}

llvm::Expected<DiscBoot> findDiscBoot(llvm::ArrayRef<uint8_t> Bytes) {
  llvm::Expected<iso9660::Disc> Disc = iso9660::Disc::open(Bytes);
  if (!Disc)
    return Disc.takeError();
  if (Disc->system() != kSystem)
    return failure("the volume's system is " + Disc->system() + ", not " +
                   kSystem);
  DiscBoot Boot;
  Boot.Volume = Disc->volume().str();
  llvm::Expected<iso9660::Entry> Config = Disc->find("SYSTEM.CNF");
  if (!Config) {
    llvm::consumeError(Config.takeError());
    Boot.Path = "PSX.EXE";
  } else {
    llvm::Expected<std::vector<uint8_t>> Text =
        Disc->read(*Config, limits::loader::kMaxDiscConfigBytes);
    if (!Text)
      return Text.takeError();
    const llvm::StringRef Lines(reinterpret_cast<const char *>(Text->data()),
                                Text->size());
    std::optional<std::string> Line = value(Lines, "BOOT2");
    Boot.Console = Line ? 2 : 1;
    if (!Line)
      Line = value(Lines, "BOOT");
    if (!Line)
      return failure("SYSTEM.CNF names no boot file");
    std::optional<std::string> Path = pathOf(*Line);
    if (!Path)
      return failure("SYSTEM.CNF's boot file " + *Line +
                     " is on no drive of the disc");
    Boot.Path = llvm::StringRef(*Path)
                    .take_until([](char C) { return C == ';'; })
                    .str();
  }
  return Boot;
}

llvm::Expected<DiscBoot> readDiscBoot(llvm::ArrayRef<uint8_t> Bytes) {
  llvm::Expected<DiscBoot> Found = findDiscBoot(Bytes);
  if (!Found)
    return Found.takeError();
  DiscBoot Boot = std::move(*Found);
  llvm::Expected<iso9660::Disc> Disc = iso9660::Disc::open(Bytes);
  if (!Disc)
    return Disc.takeError();
  llvm::Expected<iso9660::Entry> File = Disc->find(Boot.Path);
  if (!File)
    return File.takeError();
  llvm::Expected<std::vector<uint8_t>> Program =
      Disc->read(*File, limits::loader::kMaxDiscBootFileBytes);
  if (!Program)
    return Program.takeError();
  Boot.Bytes = std::move(*Program);
  return Boot;
}

llvm::Expected<BinaryImage>
PSXDiscLoader::load(const std::filesystem::path &Path) {
  auto Buffer = readFileBuffer(Path, BinaryFormat::Raw, Progress);
  if (!Buffer)
    return Buffer.takeError();
  return loadBuffer((*Buffer)->getMemBufferRef());
}

llvm::Expected<BinaryImage>
PSXDiscLoader::loadBuffer(llvm::MemoryBufferRef Buffer) {
  llvm::Expected<DiscBoot> Boot =
      readDiscBoot(llvm::arrayRefFromStringRef(Buffer.getBuffer()));
  if (!Boot)
    return Boot.takeError();
  // The boot file's name on the disc, after the disc's.
  const std::string Name =
      (Buffer.getBufferIdentifier() + ":" + Boot->Path).str();
  const llvm::MemoryBufferRef File(llvm::toStringRef(Boot->Bytes), Name);
  if (hasPSXHeader(Boot->Bytes)) {
    PSXLoader Executable;
    return Executable.loadBuffer(File);
  }
  if (llvm::identify_magic(File.getBuffer()) ==
      llvm::file_magic::elf_executable) {
    ELFLoader Executable;
    return Executable.loadBuffer(File);
  }
  return failure("the boot file " + Boot->Path +
                 " is neither a PS-X EXE nor an ELF executable");
}

} // namespace neverd::psx

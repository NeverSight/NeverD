//===- RawLoader.h - Binary files no header describes -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// The load dialog's "Binary file": a file's bytes read as code of the
// processor the user names, mapped at the address the user names.  Nothing
// in such a file states the platform its code was built for; the user names
// it, or detection reads it from the code, and its conventions -- System V,
// Windows or Apple -- are the ones the image's abiFormat() selects.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_RAW_RAWLOADER_H
#define NEVERD_LOADER_RAW_RAWLOADER_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

/// How to read a binary file: Size of its bytes from Offset on (0 for the
/// rest of the file) as code of one processor, mapped at Base.
struct RawLoadOptions {
  /// The processor the bytes are read as; Unknown until the user names one
  /// or identification reads it from the bytes.
  Arch TheArch = Arch::Unknown;
  InstructionMode Mode = InstructionMode::Default;
  /// Whether identification chose the processor rather than the user, and
  /// what it read it from.
  bool ProcessorDetected = false;
  std::string ProcessorEvidence;
  va_t Base = 0;
  uint64_t Offset = 0;
  uint64_t Size = 0;
  /// Where execution starts. Defaults to the reset PC for a mapped vector
  /// table, the RAM entry for a multiboot image and Base for a flat binary.
  std::optional<va_t> Entry;
  /// The platform whose conventions the code follows: ELF for System V and
  /// AAPCS, COFF for Windows, MachO for Apple.  None until the user names
  /// one or detection reads it from the code.
  std::optional<BinaryFormat> Platform;
  /// Whether detection chose Platform rather than the user.
  bool PlatformDetected = false;
  /// What detection read the platform from, for the user to check.
  std::string PlatformEvidence;
  /// The selected 68000 bytes begin with the 64 system vectors. A cartridge
  /// header establishes this independently of the option.
  bool Vectors = false;
  /// Further 68000 entry addresses asserted by the caller.
  std::vector<va_t> AdditionalEntries;

  /// Check the processor-specific fields before interpreting any addresses.
  llvm::Error validateProcessorOptions() const;
};

/// Keep the command help and the load dialog's diagnostic in sync with
/// the names accepted by parseRawProcessor.
inline constexpr llvm::StringLiteral kRawProcessorHelp =
    "Choose a processor for a binary file (auto"
#define NEVERD_RAW_PROCESSOR(Spelling, A, M) ", " Spelling
#include "neverd/loader/Raw/RawLoader.def"
    "). The default, auto, identifies the processor from the bytes";

/// The processor named \p Name in RawLoader.def, or none.
std::optional<std::pair<Arch, InstructionMode>>
parseRawProcessor(llvm::StringRef Name);
/// The name RawLoader.def gives a processor, empty when a binary file cannot
/// be read as it.
llvm::StringRef getRawProcessorName(Arch TheArch, InstructionMode Mode);
/// The platform named \p Name in RawLoader.def ("sysv", "windows" or
/// "darwin"), as the format whose conventions it follows, or none.
std::optional<BinaryFormat> parseRawPlatform(llvm::StringRef Name);
/// The load option name RawLoader.def gives the platform whose conventions
/// \p Format images follow, empty for none.
llvm::StringRef getRawPlatformName(BinaryFormat Format);
/// The name the user reads for that platform ("System V", "Windows",
/// "Apple"), empty for none.
llvm::StringRef getRawPlatformText(BinaryFormat Format);

namespace gba {
/// ARM reset destination of a linear cartridge. Prefix must include the
/// header. Check the branch destination against the complete file length.
std::optional<uint32_t> resetTarget(llvm::ArrayRef<uint8_t> Prefix,
                                    uint64_t FileBytes);
} // namespace gba

enum class RawHeader : uint8_t {
  None,
  M68KVectors,
  MegaDrive,
  GameBoyAdvance,
  GameBoyAdvanceMultiboot
};

struct RawMapping {
  uint64_t Size;
  va_t Entry;
  Bitness Bits;
  RawHeader Header = RawHeader::None;
  uint64_t CodeOffset = 0;
};

/// Interpret an explicitly selected processor's file and address extents.
llvm::Expected<RawMapping> resolveRawMapping(const RawLoadOptions &Options,
                                             uint64_t FileSize);

/// Resolve a mapping against the file, including any reset PC and data-only
/// prefix. Inspection and loading must agree on the first executable byte.
llvm::Expected<RawMapping> resolveRawMapping(const RawLoadOptions &Options,
                                             llvm::ArrayRef<uint8_t> File);

class RawLoader final : public Loader {
public:
  explicit RawLoader(RawLoadOptions Options) : Options(std::move(Options)) {}
  /// Only a self-identifying boot image can select a binary loader without
  /// an explicit processor and mapping. ISA statistics alone cannot.
  static std::unique_ptr<RawLoader> detect(llvm::ArrayRef<uint8_t> Bytes);
  llvm::Expected<BinaryImage> load(const std::filesystem::path &Path) override;
  llvm::Expected<BinaryImage> loadBuffer(llvm::MemoryBufferRef Buffer) override;

private:
  RawLoadOptions Options;
};

} // namespace neverd

#endif // NEVERD_LOADER_RAW_RAWLOADER_H

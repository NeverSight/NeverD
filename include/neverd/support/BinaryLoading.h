//===- BinaryLoading.h - Binary format auto-detection ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Auto-detects binary format (ELF, PE, Mach-O) by magic bytes and loads
/// via the appropriate Loader.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_BINARYLOADING_H
#define NEVERD_SUPPORT_BINARYLOADING_H

#include "neverd/loader/Archive/MemberChoice.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Raw/RawLoader.h"
#include "neverd/support/LoadProgress.h"

#include "llvm/Support/Error.h"

#include <filesystem>
#include <map>
#include <set>

namespace neverd {

/// The loader the user chose for a file, as the load dialog's rows name them.
struct LoaderChoice {
  /// Unknown reads the file as its header or contents say, and refuses a
  /// file only its name ties to a format; EVM reads it as EVM bytecode; Raw
  /// as a binary file of a processor at an address, as Raw places it.
  BinaryFormat Format = BinaryFormat::Unknown;
  RawLoadOptions Raw;
  /// Exact install name from an arm64e dyld shared cache's image catalogue.
  /// Empty selects an ordinary file. Requires a path with its subcache files.
  std::string MachOSharedCacheImage;
  /// The slice of a universal Mach-O file to read, by the architecture name
  /// its header gives (`arm64`, `x86_64`); empty reads the host's, else the
  /// first that reads. Any other file is refused with one.
  std::string MachOSlice;
  /// The member of a static library to read; empty reads its only object
  /// file. Any other file is refused with one.
  archive::MemberChoice ArchiveMember;
  /// Instruction states explicitly selected for unmarked AArch32 functions.
  std::map<va_t, InstructionMode> ARMFunctionModes;
  /// The view of a hybrid PE image to read (Loader::setHybridView): `x64`
  /// for its x64 code; empty for its ARM64 and ARM64EC code. Any other file
  /// is refused with one.
  std::string HybridView;
  /// A session-registered processor, never a path or import name. Raw.Offset
  /// and Raw.Entry are the only optional overrides for a processor mapping.
  std::string ProcessorPlugin;
  std::string Processor;
};

/// Load-time work-set for a single-function CLI/C-API request.  Empty keeps
/// the historical full-image decode.
struct BinaryLoadOptions {
  std::set<va_t> OnlyFunctionEntries;
  LoaderChoice Choice;
  /// Caller-asserted instruction state at exact AArch32 function entries.
  /// Use only when the binary lacks mode evidence; conflicting evidence fails.
  std::map<va_t, InstructionMode> ARMFunctionModes;
  /// Read the image's static symbol table (BinaryImage::ReadsStaticSymbols).
  /// Declining it for an object file, whose relocations name its symbols,
  /// fails the load.
  bool ReadStaticSymbols = true;
  /// Compute the digest of the file (BinaryImage::InputFileSHA256). A caller
  /// that names no file by its contents may decline it: it reads every byte.
  bool DigestInput = true;
  /// Borrowed only during loadBinary/loadBinaryBuffer. No callback is retained
  /// by the returned image. Cancellation returns operation_canceled.
  LoadProgress Progress;
};

/// Normalize every externally sourced text field in an already loaded image so
/// downstream diagnostics and JSON writers receive valid UTF-8.
void normalizeBinaryMetadata(BinaryImage &Img);

/// Auto-detect binary format from magic bytes and load via the appropriate
/// loader. Returns an error if the format is unrecognized.
llvm::Expected<BinaryImage> loadBinary(const std::filesystem::path &Path,
                                       const BinaryLoadOptions &Opts = {});
/// Load a selected immutable native byte image, without host file access or
/// extension-based guessing. Universal Mach-O requires explicit slice selection
/// and is refused here. File-specific loader choices are also refused. The
/// returned image owns its data.
llvm::Expected<BinaryImage>
loadBinaryBuffer(llvm::MemoryBufferRef Buffer,
                 const BinaryLoadOptions &Opts = {});

} // namespace neverd

#endif // NEVERD_SUPPORT_BINARYLOADING_H

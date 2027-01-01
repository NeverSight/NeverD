//===- CortexM.h - Binary files a Cortex-M vector table opens ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// A Cortex-M part boots from a vector table: the initial stack pointer, then
// the Thumb addresses of its exception and interrupt handlers.  A flash
// image that opens with one names its processor, its entry and, through the
// absolute addresses it holds, where it runs.  RawFingerprints.def bounds
// what is read.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_RAW_CORTEXM_H
#define NEVERD_LOADER_RAW_CORTEXM_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

/// A handler a Cortex-M vector table names.
struct CortexMVector {
  /// The exception number: 1 Reset up to 15 SysTick, then 16 + n for
  /// interrupt n.
  unsigned Exception = 0;
  /// The handler's address, without the Thumb bit.
  va_t Handler = 0;
};

/// Where an image a Cortex-M vector table opens runs, and how firmly the
/// image's own absolute addresses say so.
struct CortexMPlacement {
  va_t Base = 0;
  /// The Reset handler, without the Thumb bit.
  va_t Entry = 0;
  /// Absolute addresses the image holds that land, mapped at Base, on the
  /// start of a string or on a call target its relative branches reach; and
  /// the most any other possible base collects.
  unsigned Votes = 0;
  unsigned RunnerUpVotes = 0;
  /// Whether those addresses single Base out.  When they do not, Base is the
  /// lowest boundary of the image's size at which every handler still
  /// starts code in the image.
  bool Confirmed = false;
};

/// Whether \p Bytes, a binary file's contents, open with a Cortex-M vector
/// table: the stack pointer in RAM, Reset and HardFault with the Thumb bit,
/// the other early handlers unused or Thumb, the reserved words zero, and
/// every handler near the others.
bool isCortexMVectorTable(llvm::ArrayRef<uint8_t> Bytes);

/// Where \p Bytes run when a Cortex-M vector table opens them; none when
/// none does.
std::optional<CortexMPlacement>
placeCortexMImage(llvm::ArrayRef<uint8_t> Bytes);

/// The handlers the vector table opening \p Bytes names, the bytes mapped
/// at \p Base: the architectural exceptions that have one, then the
/// interrupts, until a word that is neither zero nor the address of code in
/// the image.
std::vector<CortexMVector> readCortexMVectors(llvm::ArrayRef<uint8_t> Bytes,
                                              va_t Base);

/// The vector tables a section or a segment of the loaded \p Image starts
/// with, each from the word of the stack pointer to the end of the last
/// handler's. The handlers may lie in other memory than the table, as where a
/// firmware keeps it in RAM. None for a processor of another profile.
std::vector<std::pair<va_t, va_t>>
cortexMVectorTables(const BinaryImage &Image);

/// Does a validated vector table name the image's code entry as Reset?
bool isCortexMResetEntry(const BinaryImage &Image);

/// Thumb code the image mapped at \p Base takes the address of: the targets
/// of aligned words that hold a Thumb address in the image and that its
/// code loads as a literal or a table of them holds, where the target
/// follows the end of other code, a literal pool or padding, as a function
/// does.  Such an address may still be data that only looks like one;
/// discovery decides.
std::vector<va_t> readCortexMCodePointers(llvm::ArrayRef<uint8_t> Bytes,
                                          va_t Base);

/// The name CMSIS gives the handler of exception \p Exception, such as
/// "HardFault_Handler" or "IRQ5_Handler".
std::string cortexMHandlerName(unsigned Exception);

} // namespace neverd

#endif // NEVERD_LOADER_RAW_CORTEXM_H

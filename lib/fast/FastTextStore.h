//===- FastTextStore.h - Function texts kept until written ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The text of a whole image is written in the order of its functions, once
/// the last of them is done: until then every finished text is kept, and a
/// later round may write one again. Nothing reads a finished text before it
/// is written out, so once those kept in memory pass a bound the rest are
/// gathered a buffer at a time into a temporary file and read back at the
/// end. A file on a memory-backed file system holds nothing memory
/// would not: the system's temporary directory is tried, then /var/tmp,
/// and where neither is on disk, or no file can be made or written, memory
/// keeps the texts, a buffer whose write failed included.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTTEXTSTORE_H
#define NEVERD_LIB_FAST_FASTTEXTSTORE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::fast {

class TextStore {
public:
  /// \p Count functions, of which memory holds the texts up to \p Bound
  /// bytes before later ones go to the file, \p Buffer bytes at a time.
  TextStore(size_t Count, size_t Bound, size_t Buffer = size_t{1} << 20);
  virtual ~TextStore();
  TextStore(const TextStore &) = delete;
  TextStore &operator=(const TextStore &) = delete;

  /// Takes \p Text, function \p I's finished text, which replaces any it was
  /// given before: memory keeps it while what it holds stays within the
  /// bound, and otherwise it waits for the file and \p Text is emptied.
  /// Workers may call this at once for different functions.
  void keep(size_t I, std::string &Text);
  /// Writes every function's text to \p OS, in their order: the one in
  /// \p Kept where memory has it, or what the store holds of it. Several
  /// threads read the file back, and one at a time writes. Called once every
  /// keep() has returned.
  llvm::Error write(llvm::ArrayRef<std::string> Kept, llvm::raw_ostream &OS);
  /// Whether the file holds any text.
  bool spilled() const { return End != 0; }

protected:
  /// Appends \p Bytes to the file; false where they cannot all be written.
  virtual bool append(llvm::StringRef Bytes);
  /// Reads \p Into whole from the file, from \p Offset on. Threads may call
  /// this at once.
  virtual llvm::Error readBack(uint64_t Offset,
                               llvm::MutableArrayRef<char> Into) const;

private:
  /// Makes the file; false where it cannot be made on disk.
  bool open();
  /// Writes the gathered texts to the file, or keeps them in memory where
  /// it cannot take them. Under Lock.
  void flush();

  enum class Kind : uint8_t { Memory, Gathered, File, Retained };
  struct Place {
    Kind Where = Kind::Memory;
    uint32_t Buffer = 0;
    uint64_t Offset = 0;
    uint64_t Size = 0;
  };
  uint64_t sizeOf(size_t I, llvm::ArrayRef<std::string> Kept) const;
  std::vector<Place> Places;
  /// The bytes memory holds of the texts it keeps in their own strings.
  std::vector<size_t> Held;
  size_t HeldBytes = 0;
  const size_t Bound;
  const size_t BufferBytes;
  std::mutex Lock;
  /// Texts waiting for the file, and which function's each is, by offset.
  std::string Gathered;
  std::vector<std::pair<size_t, uint64_t>> GatheredOf;
  /// Gathered texts a failed write left in memory.
  std::vector<std::string> Retained;
  std::optional<llvm::sys::fs::TempFile> File;
  std::unique_ptr<llvm::raw_fd_ostream> Out;
  uint64_t End = 0;
  bool Unusable = false;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTTEXTSTORE_H

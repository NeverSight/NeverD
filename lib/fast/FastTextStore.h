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
/// moved into a temporary file and read back in order at the end. A file on
/// a memory-backed file system holds nothing memory would not, so there the
/// texts stay in memory, as they do where no temporary file can be made.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTTEXTSTORE_H
#define NEVERD_LIB_FAST_FASTTEXTSTORE_H

#include "llvm/Support/Error.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace neverd::fast {

class TextStore {
public:
  /// \p Count functions, of which memory holds the texts up to \p Bound
  /// bytes before later ones go to the file.
  TextStore(size_t Count, size_t Bound);
  ~TextStore();
  TextStore(const TextStore &) = delete;
  TextStore &operator=(const TextStore &) = delete;

  /// Takes \p Text, function \p I's finished text, which replaces any it was
  /// given before: memory keeps it while what it holds stays within the
  /// bound, and otherwise the file takes it and \p Text is emptied. Where
  /// the file cannot take it, \p Text keeps it. Workers may call this at once
  /// for different functions.
  void keep(size_t I, std::string &Text);
  /// Writes function \p I's text: \p Kept where memory has it, or what the
  /// file holds of it. Called once every keep() has returned.
  llvm::Error write(size_t I, const std::string &Kept, llvm::raw_ostream &OS);
  /// Whether the file holds any text.
  bool spilled() const { return Spilled; }

private:
  /// Makes the file, under Lock; false where it cannot be made, or would
  /// lie in memory.
  bool open();

  struct Place {
    uint64_t Offset = 0;
    uint64_t Size = 0;
    bool InFile = false;
  };
  std::vector<Place> Where;
  /// The bytes memory holds of each function's text, and of all of them.
  std::vector<size_t> Held;
  std::atomic<size_t> HeldBytes{0};
  const size_t Bound;
  std::mutex Lock;
  std::optional<llvm::sys::fs::TempFile> File;
  std::unique_ptr<llvm::raw_fd_ostream> Out;
  uint64_t End = 0;
  bool Unusable = false;
  bool Spilled = false;
  bool Flushed = false;
  /// Bytes the file is written in at a time.
  static constexpr size_t kWriteBuffer = size_t{1} << 20;
  std::string Scratch;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTTEXTSTORE_H

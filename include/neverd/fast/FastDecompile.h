//===- FastDecompile.h - Fast whole-image pseudocode ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route: whole-image pseudocode from one pass over each
/// function's lifted instructions. Native functions share the loader,
/// detector, decoder and lifters with the default pipeline. VM functions
/// use their instruction decoder and C emitter. Its text is for reading: it is
/// not recompilable, and no patch can be made from it. A partial listing
/// marks skipped instructions and open paths. A function with no usable
/// listing is left out with its reason.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_FAST_FASTDECOMPILE_H
#define NEVERD_FAST_FASTDECOMPILE_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

class StatedFunctions;

struct FastDecompileStats {
  /// Functions asked for, and those left out with a note.
  size_t Functions = 0;
  size_t LeftOut = 0;
  /// Those whose code reads an argument that what is stated of them does not
  /// have: they are read from their code, as if nothing were stated.
  size_t Contradicted = 0;
  /// Instructions decoded and operations lifted in the functions kept.
  uint64_t Instructions = 0;
  uint64_t Operations = 0;
  /// Of those operations, the ones evaluated: the rest compute what
  /// nothing can see, as a flag that is written again before it is read.
  uint64_t Evaluated = 0;
  /// Texts written once more because a function they call turned out to take
  /// more, by its own text, than its callers were told.
  size_t Rewritten = 0;
};

/// One function's text as fastDecompile() writes it, and the instructions
/// its lines were written from.
struct FastFunctionText {
  va_t Entry = 0;
  /// Its heading and body; or, where it is left out, the note that says
  /// why.
  std::string Text;
  /// The lines of Text, counted from zero, that start a statement, each
  /// with the address of the instruction the statement was made from, in
  /// the order of the lines.
  std::vector<std::pair<uint32_t, va_t>> Lines;
  /// Every instruction the text was written from, in address order, with
  /// the line it is placed on for navigation: that of the first statement
  /// made from an instruction at or after it in address order, or of the
  /// last one where none follows, which need not be a statement the
  /// instruction contributes to. Empty where the function is left out.
  std::vector<std::pair<va_t, uint32_t>> Instructions;
  /// Why the function is left out; empty where it is written.
  std::string LeftOut;
  /// This listing contributes to the partial count in the heading. A
  /// function left out entirely has a reason in LeftOut instead.
  bool Partial = false;
};

/// What fastDecompile() writes, function by function.
struct FastDecompileOutput {
  /// The lines written before the first function.
  std::string Heading;
  /// In address order, one for each entry.
  std::vector<FastFunctionText> Functions;
};

/// Why the route does not take \p Image, or nothing when it does.
std::optional<std::string> fastDecompileRefusal(const BinaryImage &Image);

/// Writes the pseudocode of \p Functions, entries of \p Image with their
/// names, to \p OS in address order. The text is the same for any number of
/// worker threads.
llvm::Error
fastDecompile(const BinaryImage &Image,
              llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
              llvm::raw_ostream &OS, FastDecompileStats *Stats = nullptr);

/// Reads \p Functions as fastDecompile() does and gives each function's
/// text apart, with the instruction each statement's line was written
/// from, for a viewer that shows one function at a time and follows the
/// machine code from its lines. The texts are those fastDecompile() writes.
llvm::Error
fastDecompileFunctions(const BinaryImage &Image,
                       llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                       FastDecompileOutput &Output,
                       FastDecompileStats *Stats = nullptr);

/// Read one listed function with the image's full entry and name inventory.
/// Cross-function facts inferred by reading other bodies are unavailable.
llvm::Error
fastDecompileFunction(const BinaryImage &Image,
                      llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                      va_t Entry, FastDecompileOutput &Output,
                      FastDecompileStats *Stats = nullptr);

/// Give the whole-image text and instruction map when this body alone proves
/// them. An empty optional asks the viewer to read the whole program.
llvm::Expected<std::optional<FastFunctionText>>
fastDecompileIndependentFunction(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions, va_t Entry);

/// Give an exact view page when the requested function and its bounded
/// callee dependencies suffice. Otherwise the caller needs a whole-image read.
llvm::Expected<std::optional<FastFunctionText>> fastDecompileViewFunction(
    const BinaryImage &Image,
    llvm::ArrayRef<std::pair<va_t, std::string>> Functions, va_t Entry);

struct NativeFunctionIndex;

/// Read FAST pages for successive entries of the same unchanged image
/// and function inventory. The image, and what is stated of its functions,
/// must outlive the reader. Inferred call facts and instruction mappings
/// belong to each individual read.
class FastViewReader {
public:
  /// By default the reader keeps its own copy of the names. Borrow only
  /// from an unchanged inventory that outlives the reader.
  enum class NameLifetime { Borrow, Copy };

  FastViewReader(const BinaryImage &Image,
                 llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                 const StatedFunctions *Stated = nullptr);
  FastViewReader(const BinaryImage &Image,
                 llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                 const StatedFunctions *Stated, NameLifetime Lifetime);
  ~FastViewReader();

  /// An exact page, or no page if it would require reading the whole image.
  llvm::Expected<std::optional<FastFunctionText>> read(va_t Entry) const;

  /// Read a single native body under the preview instruction limit.
  /// No text on exhaustion. Its results never prove a whole-image page.
  llvm::Expected<std::optional<FastFunctionText>> preview(va_t Entry) const;

  /// Read just the native body at Entry, as fastDecompileFunction() does.
  /// This can produce a local listing even when read() has no exact page.
  llvm::Error readLocal(va_t Entry, FastDecompileOutput &Output) const;

private:
  const BinaryImage &Image;
  std::unique_ptr<const NativeFunctionIndex> Index;
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_FAST_FASTDECOMPILE_H

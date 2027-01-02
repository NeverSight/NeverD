//===- FastPrototype.h - What is stated of functions ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What something other than its code states of a function: where each
/// argument it takes arrives, with its name in the source, and what it
/// returns. The user's declaration of a function says so, else the debug
/// information. The fast route writes a function and the calls of it as
/// stated, and reads the rest from the code: a function nothing is stated
/// of, and one whose code contradicts what is stated.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_FAST_FASTPROTOTYPE_H
#define NEVERD_FAST_FASTPROTOTYPE_H

#include "neverd/Common.h"
#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Allocator.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace neverd::fast {

/// One value a function is passed, in one place.
struct StatedArgument {
  enum class Place : uint8_t { IntegerRegister, FloatingRegister, Stack };
  Place In = Place::IntegerRegister;
  /// The bytes passed there, which leave the rest of the register or of the
  /// stack word unspecified: of an argument passed by its address, those of
  /// the address.
  uint8_t Bytes = 0;
  /// The register's first byte in the register file; or the stack slot's
  /// distance from the stack pointer the function starts with.
  uint32_t At = 0;
  /// Its name in the source, or empty.
  llvm::StringRef Name;
  /// The source passes a pointer in this register. Its pointee and
  /// any later value held in the same register remain unknown.
  bool Pointer = false;
  /// Signedness of the incoming integer, before any register reuse.
  bool Signed = false;
  /// A scalar access can be to the first field of this record.
  bool RecordPointer = false;

  bool operator==(const StatedArgument &) const = default;
};

/// What is stated of one function.
struct StatedFunction {
  enum class Result : uint8_t {
    /// Not stated, or of a kind the route does not tell apart.
    Unknown,
    Nothing,
    /// An integer or an address, in the integer result register.
    Integer,
    /// A number in the floating result register.
    Floating,
  };
  Result Returns = Result::Unknown;
  /// The bytes of its result, where it returns one.
  uint8_t ResultBytes = 0;
  /// Further arguments may follow the ones listed.
  bool Variadic = false;
  /// In the order of the source, the address of a result the caller keeps
  /// room for among them.
  llvm::SmallVector<StatedArgument, 4> Arguments;
  /// The full integer result register carries a pointer on return.
  bool ResultPointer = false;
  /// A signed integer result describes only the stated low bytes.
  bool ResultSigned = false;

  bool operator==(const StatedFunction &) const = default;
};

/// Where the calling convention of \p F on \p A has what a function is given
/// and returns that is declared to take \p Parameters, and what may follow
/// them if \p Variadic, and to return \p Result. None unless its rules place
/// every one of the parameters.
std::optional<StatedFunction> statedFunction(Arch A, BinaryFormat F,
                                             const TypeRef &Result,
                                             llvm::ArrayRef<TypeRef> Parameters,
                                             bool Variadic = false);

/// What code that is both \p A and \p B, as a linker that found them identical
/// leaves it, takes and returns: it reads no argument that only one of them
/// is given, and returns what either says.
StatedFunction statedOfBoth(StatedFunction A, StatedFunction B);

/// What is stated of a program's functions, by entry. Filled once, then read
/// by every worker.
class StatedFunctions {
public:
  /// Adds what is stated of the function at \p Entry, in place of what was,
  /// with its own copies of the names.
  void add(va_t Entry, StatedFunction Function);
  /// Give an unlisted \p Entry the declaration at \p Source, if known.
  /// The entries share storage until either declaration is replaced.
  bool share(va_t Entry, va_t Source);
  /// What is stated of the function at \p Entry, or null.
  const StatedFunction *find(va_t Entry) const;
  /// Calls \p Visit with each entry and what is stated of its function.
  template <typename Fn> void forEach(Fn Visit) const {
    for (const auto &[Entry, At] : Index)
      Visit(Entry, Functions[At.Slot]);
  }
  /// Makes room for \p Count functions.
  void reserve(size_t Count) { reserve(Count, Count); }
  /// Reserve \p Count entries with \p Distinct declarations between them.
  void reserve(size_t Count, size_t Distinct) {
    Index.reserve(static_cast<unsigned>(Count));
    Functions.reserve(Distinct);
  }
  size_t size() const { return Index.size(); }
  bool empty() const { return Index.empty(); }

private:
  struct Location {
    uint32_t Slot = 0;
    bool Shared = false;
  };
  llvm::DenseMap<va_t, Location> Index;
  std::vector<StatedFunction> Functions;
  llvm::BumpPtrAllocator Names;
};

} // namespace neverd::fast

#endif // NEVERD_FAST_FASTPROTOTYPE_H

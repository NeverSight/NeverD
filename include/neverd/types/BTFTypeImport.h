//===- BTFTypeImport.h - Linux kernel local types --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TYPES_BTFTYPEIMPORT_H
#define NEVERD_TYPES_BTFTYPEIMPORT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace neverd::types {
class TypeLibrary;

struct BTFTypeImportStats {
  unsigned Structs = 0;
  unsigned Unions = 0;
  unsigned Enums = 0;
  unsigned DeclaredOnly = 0;
  std::vector<std::string> Skipped;
  std::vector<std::string> Conflicts;
};

/// Import a little-endian .BTF section, or locate it inside a recognized
/// flat Image. A flat image with no BTF leaves the library unchanged. Decode
/// IDs against this table alone; the caller supplies a fresh program library.
llvm::Expected<BTFTypeImportStats> importBTFTypes(llvm::ArrayRef<uint8_t> Bytes,
                                                  TypeLibrary &Into,
                                                  bool FlatImage);

using BTFIntegerFunctionVisitor = llvm::function_ref<void(
    llvm::StringRef Name, llvm::ArrayRef<uint16_t> Widths, bool Variadic)>;

/// Visit the scalar parameter prefixes of uniquely named definitions
/// in a linked .BTF section. A width is the byte size of an integer, enum or
/// pointer, not its ABI slot width. The 64-bit kernel visitor also accepts
/// an unpadded struct parameter containing exactly one such scalar.
/// No callback precedes table validation.
/// The callback borrows both views for this invocation only.
llvm::Error visitBTFIntegerFunctions(llvm::ArrayRef<uint8_t> Bytes,
                                     unsigned PointerBytes,
                                     BTFIntegerFunctionVisitor Visit);

/// A validated view borrowing the linked table. Keep it with its image.
class BTFIntegerCallIndex;
llvm::Expected<std::shared_ptr<const BTFIntegerCallIndex>>
indexBTFIntegerCalls(llvm::ArrayRef<uint8_t> Bytes, unsigned PointerBytes);

struct BTFIntegerCallback {
  llvm::SmallVector<uint16_t, 6> Widths;
  uint16_t ResultBytes = 0; // zero for void
};

/// A uniquely named definition can be the callback itself (no loads)
/// or return the record from which the callback is loaded. This does not
/// establish that a literal or a call actually refers to that definition.
std::optional<BTFIntegerCallback>
btfDefinitionCallback(const BTFIntegerCallIndex &Index,
                      llvm::StringRef Function,
                      llvm::ArrayRef<uint32_t> ResultOffsets, unsigned Limit);

/// Follow a caller parameter through full-width pointer loads at the given
/// byte offsets. Never infer a callback from the field offset alone.
std::optional<BTFIntegerCallback>
btfIntegerCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Caller,
                   unsigned Parameter, llvm::ArrayRef<uint32_t> Offsets,
                   unsigned RegisterCount);

/// The receiver points to an embedded base, not the beginning of its
/// operations table. Require a unique embedding and a method accepting the
/// same receiver. The caller supplies the independently known record pair.
std::optional<BTFIntegerCallback>
btfContainerCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Caller,
                     unsigned Parameter, llvm::StringRef Receiver,
                     llvm::StringRef LinkName, llvm::StringRef Container,
                     uint32_t Field, uint32_t Distance, unsigned Limit);

/// Resolve a pointer field in a uniquely named struct. The caller must
/// independently bind the object to the record and supply its byte size.
std::optional<BTFIntegerCallback>
btfRecordCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Record,
                  uint32_t Size, uint32_t Offset, unsigned RegisterCount);

/// As above, but each displacement after the first dereferences the
/// previous member. An embedded object is not a pointer hop.
std::optional<BTFIntegerCallback>
btfRecordCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Record,
                  uint32_t Size, llvm::ArrayRef<uint32_t> Offsets,
                  unsigned RegisterCount);

/// For an independently established local record, match the complete
/// path *and* the terminal member name. No image object or size is implied.
std::optional<BTFIntegerCallback>
btfNamedCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Record,
                 llvm::ArrayRef<uint32_t> Offsets, llvm::StringRef Member,
                 unsigned RegisterCount);

/// The first argument must be a pointer to a record, all arguments must
/// fit in registers, and there must be no hidden result or varargs.
bool btfHasRecordReceiver(const BTFIntegerCallIndex &Index,
                          llvm::StringRef Function, unsigned RegisterCount);

/// A function absent from BTF may forward the same receiver to a unique
/// typed peer and a method whose first argument has that exact type.
std::optional<BTFIntegerCallback>
btfForwardedCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Caller,
                     llvm::StringRef Peer, llvm::ArrayRef<uint32_t> Offsets,
                     unsigned RegisterCount);

/// A dispatch guarded by a linked implementation and forwarding its receiver
/// must agree with the receiver member's prototype, including the type IDs.
std::optional<BTFIntegerCallback>
btfGuardedSelfCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Guard,
                       unsigned Receiver, uint32_t Offset,
                       unsigned RegisterCount);

} // namespace neverd::types

#endif // NEVERD_TYPES_BTFTYPEIMPORT_H

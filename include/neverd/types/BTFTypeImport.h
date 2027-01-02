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

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace neverd::types {
class TypeLibrary;

/// A linked DATASEC and its variables. Names borrow the caller's BTF bytes.
struct BTFDataSection {
  struct Variable {
    llvm::StringRef Name;
    uint32_t Offset, Size;
  };
  uint32_t Size;
  std::vector<Variable> Variables;
};

/// Locate a single fully resolved section. An absent table or section
/// returns nullopt. Invalid IDs, ambiguous sections and invalid ranges fail.
llvm::Expected<std::optional<BTFDataSection>>
readBTFDataSection(llvm::ArrayRef<uint8_t> Bytes, bool FlatImage,
                   llvm::StringRef Name);

struct BTFTypeImportStats {
  unsigned Structs = 0;
  unsigned Unions = 0;
  unsigned Enums = 0;
  unsigned DeclaredOnly = 0;
  std::vector<std::string> Skipped;
  std::vector<std::string> Conflicts;
};

/// Borrow the unique embedded .BTF payload of a recognized flat Image.
/// An absent table returns an empty view, not an index into arbitrary bytes.
llvm::Expected<llvm::ArrayRef<uint8_t>>
embeddedBTF(llvm::ArrayRef<uint8_t> Image);

/// Import a little-endian .BTF section, or locate it inside a recognized
/// flat Image. A flat image with no BTF leaves the library unchanged. Decode
/// IDs against this table alone; the caller supplies a fresh program library.
llvm::Expected<BTFTypeImportStats> importBTFTypes(llvm::ArrayRef<uint8_t> Bytes,
                                                  TypeLibrary &Into,
                                                  bool FlatImage);

enum class BTFModuleKind { Standalone, Split, Invalid };

/// Classify a module section by its header and string-table framing. Type
/// records and any base-kernel references are checked during import.
BTFModuleKind moduleBTFKind(llvm::ArrayRef<uint8_t> Module);

/// Import a module with its own IDs and strings. A split table leaves the
/// library unchanged until the caller supplies the matching kernel.
llvm::Expected<BTFTypeImportStats>
importModuleBTFTypes(llvm::ArrayRef<uint8_t> Module, TypeLibrary &Into);

/// Import a kernel and one matching module's split BTF into a fresh library.
/// The base contributes the initial IDs and string offsets. The caller checks
/// image identity and supplies a full base, not a distilled .BTF.base section.
llvm::Expected<BTFTypeImportStats>
importSplitBTFTypes(llvm::ArrayRef<uint8_t> Base,
                    llvm::ArrayRef<uint8_t> Module, TypeLibrary &Into,
                    bool FlatImage);

/// Resolve a distilled module's references against the full kernel. Neither
/// the original split table nor its compact .BTF.base is modified.
llvm::Expected<BTFTypeImportStats> importDistilledBTFTypes(
    llvm::ArrayRef<uint8_t> Base, llvm::ArrayRef<uint8_t> Distilled,
    llvm::ArrayRef<uint8_t> Module, TypeLibrary &Into, bool FlatImage);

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

/// Locate and validate a single embedded table, borrowing its image bytes.
/// A flat image without BTF yields a null index.
llvm::Expected<std::shared_ptr<const BTFIntegerCallIndex>>
indexEmbeddedBTFIntegerCalls(llvm::ArrayRef<uint8_t> Image,
                             unsigned PointerBytes);

/// Includes duplicate FUNC names and external declarations.
bool btfHasFunction(const BTFIntegerCallIndex &Index, llvm::StringRef Name);

/// Number of ID slots in this validated table, including void at zero.
size_t btfTypeCount(const BTFIntegerCallIndex &Index);

/// Return the table's borrowed spelling of a uniquely defined, non-extern
/// FUNC, or an empty view. Within one index every lookup of the same
/// definition borrows the same bytes, independent of the query buffer.
/// ID receives the FUNC ID (not its prototype), or zero for a miss.
/// This establishes neither its address nor its ABI.
llvm::StringRef btfDefinitionName(const BTFIntegerCallIndex &Index,
                                  llvm::StringRef Name, uint32_t *ID = nullptr);

/// Two unique FUNC definitions, in order, with at most the second
/// definition's FUNC_PROTO between them. This alone implies no address.
bool btfAdjacentDefinitions(const BTFIntegerCallIndex &Index, uint32_t Left,
                            uint32_t Right);

/// Lossless scalar register widths with signedness and pointer class.
/// An opaque pointer does not imply a particular pointee layout. Zero
/// bytes denotes a void result, never a parameter or an ellipsis.
struct BTFScalar {
  uint8_t Bytes = 0;
  bool Signed = false;
  bool Pointer = false;
  /// A pointer directly to a struct or union. No layout or tag is implied.
  bool RecordPointer = false;
};

struct BTFScalarDefinition {
  struct Parameter {
    BTFScalar Type;
    std::string Name;
  };
  BTFScalar Result;
  std::vector<Parameter> Parameters;
};

/// Own the names so the declaration survives copying or unmapping the
/// input image. An empty fixed parameter list is valid. Aggregates and
/// variadic signatures are excluded. RequireStatic also rejects a FUNC
/// with global linkage when the caller needs a private definition.
std::optional<BTFScalarDefinition>
btfScalarDefinition(const BTFIntegerCallIndex &Index, llvm::StringRef Name,
                    unsigned RegisterCount, bool RequireStatic = false);

/// As above, for a FUNC ID returned by btfDefinitionName in this same
/// table. Reject invalid IDs and ambiguous names even on this path.
std::optional<BTFScalarDefinition>
btfScalarDefinitionByID(const BTFIntegerCallIndex &Index, uint32_t ID,
                        unsigned RegisterCount, bool RequireStatic = false);

/// For a target with a direct register return, project a struct with a
/// single, exactly fitting unsigned 64-bit member onto its carrier.
/// Parameter checks are those of btfScalarDefinitionByID. This does not
/// make the record a scalar type for comparison or callback matching.
std::optional<BTFScalarDefinition>
btfUnsignedWordResultByID(const BTFIntegerCallIndex &Index, uint32_t ID,
                          unsigned RegisterCount);

/// A unique complete struct with neither fields nor storage. A forward
/// declaration, union or missing type cannot establish this.
bool btfEmptyStruct(const BTFIntegerCallIndex &Index, llvm::StringRef Tag);

/// Match a pointer parameter to a unique named struct, a named integer
/// or a function prototype. Argument positions start at zero.
enum class BTFPointerTarget { Struct, Integer, Function };
bool btfPointsTo(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                 unsigned Position, BTFPointerTarget Kind,
                 llvm::StringRef Name);

/// A complete, unique struct consisting of exactly the two named
/// fields, each a pointer back to this same struct, without padding.
bool btfSelfPointerPair(const BTFIntegerCallIndex &Index, llvm::StringRef Tag,
                        llvm::StringRef First, llvm::StringRef Second);

/// Return true only for an actual by-value enum result with this tag.
/// A typedef spelling alone, an integer or a pointer cannot establish it.
bool btfReturnsNamedEnum(const BTFIntegerCallIndex &Index, llvm::StringRef Name,
                         llvm::StringRef Tag);

/// Compare two pointer positions in a unique definition, retaining
/// pointee identity. Zero selects the result, arguments start at one.
bool btfSamePointerPositions(const BTFIntegerCallIndex &Index,
                             llvm::StringRef Name, unsigned A, unsigned B);

/// Compare two unique FUNC IDs from the same BTF name index. Check
/// pointer targets before reducing them to opaque register-sized values.
/// Parameter names may differ. Neither spelling establishes an address.
bool btfSameScalarTypes(const BTFIntegerCallIndex &Index, uint32_t A,
                        uint32_t B);

struct BTFScalarParameter {
  enum class Kind : uint8_t { Pointer, Signed, Unsigned };
  Kind Type;
  uint16_t Bytes;
  /// Known extent of the immediately pointed-to volatile object. Zero
  /// gives no access evidence. A volatile pointer has no such implication.
  uint32_t VolatilePointeeBytes = 0;
  /// Size of a directly pointed-to struct with neither const nor volatile.
  uint32_t WritableStructBytes = 0;
};

/// A uniquely named void definition with only full-width integers and
/// pointers. Unlike register widths alone, this preserves pointer identity
/// and signedness; a wrapper record or a variadic tail is not a scalar.
std::optional<llvm::SmallVector<BTFScalarParameter, 8>>
btfVoidParameters(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                  unsigned Limit);

/// A unique definition returning a record wider than two pointer-sized
/// registers, with a non-floating scalar member. The target must still
/// establish the actual indirect-result register and storage use.
bool btfWideRecordResult(const BTFIntegerCallIndex &Index,
                         llvm::StringRef Function);

struct BTFUnaryScalar {
  BTFScalarParameter Argument;
  BTFScalarParameter Result;
};

/// Scalar carriers common to two non-variadic declarations in this
/// table. An absent result denotes void.
struct BTFMatchedSignature {
  llvm::SmallVector<BTFScalarParameter, 8> Parameters;
  std::optional<BTFScalarParameter> Result;
};

/// Require a unique named function pointer member on the record itself.
std::optional<BTFMatchedSignature>
btfMethodDefinition(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                    llvm::StringRef Record, llvm::StringRef Member,
                    unsigned Limit);

/// Require identical result and parameter IDs in two unique definitions.
/// For an API with an explicit opaque receiver, separate copies of that
/// one struct may supply the first pointer if their outer layouts agree.
std::optional<BTFMatchedSignature>
btfPairedDefinition(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                    llvm::StringRef Peer, unsigned Limit,
                    llvm::StringRef OpaqueReceiver = {});

/// A uniquely named definition taking and returning a single scalar. The
/// caller must check the physical input and output carriers independently.
std::optional<BTFUnaryScalar>
btfUnaryScalarDefinition(const BTFIntegerCallIndex &Index,
                         llvm::StringRef Function);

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

/// A scalar definition whose first parameter points to the named struct.
/// A same-width integer or a differently named struct pointer is not enough.
std::optional<BTFIntegerCallback>
btfReceiverDefinition(const BTFIntegerCallIndex &Index,
                      llvm::StringRef Function, llvm::StringRef Record,
                      unsigned RegisterCount);

/// Check record identity in addition to the scalar widths above. Each name
/// denotes a pointer to that struct; an empty parameter denotes an integer.
bool btfMatchesRecordPointers(const BTFIntegerCallIndex &Index,
                              llvm::StringRef Function, llvm::StringRef Result,
                              llvm::ArrayRef<llvm::StringRef> Parameters);

/// Does argument I of this FUNC point to a named struct with a whole
/// member at this nonzero byte offset and width? Follow embedded structs
/// through a unique layout. Repeated tags must agree on the outer layout.
/// An aggregate access does not select a union arm.
bool btfParameterMemberAt(const BTFIntegerCallIndex &Index, uint32_t ID,
                          unsigned I, uint32_t Offset, unsigned Bytes);

/// Destinations[I] lists positions in the callee that take the caller's
/// argument I by the same complete, uniquely named struct type. For
/// different positions also require the exact same parameter name.
/// The two masks identify source positions with either kind of match.
/// The caller must verify both scalar ABIs and the register transfer.
struct BTFRecordArguments {
  std::array<uint8_t, 8> Destinations{};
  uint8_t Same = 0, Moved = 0;
  /// Pointers to different complete named structs at the same position.
  /// Exclude a leading member that can share its container's address.
  /// This mask cannot supply evidence for a positive match.
  uint8_t Different = 0;
};

BTFRecordArguments btfSharedRecordArguments(const BTFIntegerCallIndex &Index,
                                            llvm::StringRef Caller,
                                            llvm::StringRef Callee);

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

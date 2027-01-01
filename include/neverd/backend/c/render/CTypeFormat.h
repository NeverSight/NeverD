//===- CTypeFormat.h - Type to C string formatting -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Type-to-C-string formatting utilities.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_RENDER_CTYPEFORMAT_H
#define NEVERD_BACKEND_C_RENDER_CTYPEFORMAT_H
#include "neverd/Common.h"
#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
class Type;
class StructType;
} // namespace llvm

namespace neverd {

struct BinaryImage;
struct SourceFrameBytes;
struct SourceImageByteObservations;
class DebugContext;
class RelocationProvenanceIndex;

/// \p Ty as C.  Throws std::invalid_argument for a type C cannot spell, such
/// as a record with neither a source name nor a supported layout.
std::string typeToC(const TypeRef &Ty, bool SourceNames = false);

/// Use the local-type renderer's identifiers for this unit, including worker
/// threads. An empty answer keeps the ordinary fallback projection.
class CRecordNameSpelling {
public:
  explicit CRecordNameSpelling(
      llvm::function_ref<std::string(llvm::StringRef)> Name);
  ~CRecordNameSpelling();
  CRecordNameSpelling(const CRecordNameSpelling &) = delete;
  CRecordNameSpelling &operator=(const CRecordNameSpelling &) = delete;

private:
  llvm::function_ref<std::string(llvm::StringRef)> Outer;
};
std::string mappedCRecordName(llvm::StringRef SourceName);

/// While one lives, typeToC spells a named record by its tag where
/// \p Keyword gives the tag's keyword for the record's name (`struct stat`):
/// a C emitter holds one for the unit it writes, whose functions or objects
/// may have the names of records, which then have no typedef beside them.
class CRecordTagSpelling {
public:
  explicit CRecordTagSpelling(
      llvm::function_ref<const char *(llvm::StringRef)> Keyword);
  ~CRecordTagSpelling();
  CRecordTagSpelling(const CRecordTagSpelling &) = delete;
  CRecordTagSpelling &operator=(const CRecordTagSpelling &) = delete;

private:
  llvm::function_ref<const char *(llvm::StringRef)> Outer;
};

/// Whether typeToC spells \p Ty, for a caller that has another type to use
/// when it does not, such as the machine type of a debug parameter.
bool hasCSpelling(const TypeRef &Ty);

/// Whether a debug type has enough layout for a C value. A named opaque
/// record can be spelled behind a pointer, but its name alone does not
/// establish a by-value argument, local, or return ABI.
bool hasCValueLayout(const TypeRef &Ty);

/// A writer's index of all sized data symbols. The image must stay unchanged
/// for the lifetime of the writer. Built only when a candidate needs a size.
class CDataSymbolSizes {
public:
  /// Like BinaryImage::dataObjectSizeAt, including differently sized aliases.
  uint64_t largestAt(const BinaryImage &Image, va_t Address);
  /// Every sized symbol containing Address must be the literal itself.
  bool permitsLiteral(const BinaryImage &Image, va_t Address, uint64_t Size);
  /// Like stringLiteralSymbolAt, with a shared index of COFF literal names.
  llvm::StringRef literalNameAt(const BinaryImage &Image, va_t Address);
  /// Given a candidate validated by stringLiteralAt, does the object itself
  /// identify the literal? An address used as a general pointer needs this
  /// evidence. An argument known to read terminated text does not.
  bool identifiesLiteral(const BinaryImage &Image, const DebugContext *Dbg,
                         va_t Address);

private:
  struct Object {
    va_t Start;
    uint64_t Size;
    /// Last byte covered by this or any earlier object.
    va_t Reach;
  };
  const BinaryImage *Indexed = nullptr;
  std::vector<Object> Objects;
  std::vector<std::pair<va_t, llvm::StringRef>> LiteralNames;
  void index(const BinaryImage &Image);
  std::vector<Object>::const_iterator lowerBound(const BinaryImage &Image,
                                                 va_t Address);
};

/// Readonly printable C/wchar image bytes as `"..."` / `L"..."`.
/// Non-ASCII or writable/executable bytes stay unnamed. Empty NUL-only
/// strings stay unnamed unless \p AllowEmpty (MSVC `??_C@` publics).  Bytes
/// that belong to a data object the image's symbols size stay unnamed too,
/// unless the object is the string: an address inside the object points
/// into it, and an object whose bytes go on past the terminator with more
/// than zeros holds more than the text.  \p Narrow reads the bytes as a
/// narrow string only: a narrow string parameter's "r", whose terminator and
/// the zeros after it read as UTF-16 L"r" too.
std::optional<std::string>
imageStringLiteral(const BinaryImage *Img, va_t Addr, bool AllowEmpty = false,
                   bool Narrow = false,
                   const RelocationProvenanceIndex *Relocations = nullptr,
                   CDataSymbolSizes *Sizes = nullptr);

/// A string literal at \p Addr as C: the image's read-only printable text
/// (imageStringLiteral), or the literal a symbol's name spells there (MSVC's
/// `??_C@`, among the image's symbols or \p Dbg's), wherever the image keeps
/// it: a kernel keeps its literals among its code.  The literal a symbol
/// spells may be empty (`L""`), and is written whole: any character, escaped
/// where it is not printable, and the zeros past its terminator.
std::optional<std::string>
stringLiteralAt(const BinaryImage *Img, const DebugContext *Dbg, va_t Addr,
                bool AllowEmpty = false,
                const RelocationProvenanceIndex *Relocations = nullptr,
                CDataSymbolSizes *Sizes = nullptr);

/// Whether \p Addr, in an executable section, begins data that the debug
/// information names there and no code claims (BinaryImage::DataInCode): a
/// kernel keeps tables among its code (`RtlpIntegerChars` in PAGE).
bool isCodeSectionData(const BinaryImage *Img, va_t Addr);

/// Whether C text starts with a string literal (`"..."`, `L"..."`, `u8"..."`,
/// `u"..."`, `U"..."`), which C takes as an array, not as an integer.
bool isStringLiteralText(llvm::StringRef Text);

/// The string that starts at \p Addr in readable, non-executable image bytes,
/// as a comment beside a reference to it reads it: its text in quotes, after
/// its encoding's name unless that is ASCII or UTF-8 (`GBK "你好"`), with
/// controls escaped, `*` and `/` kept apart and long text cut.  None when no
/// string starts there.
std::optional<std::string> imageStringComment(const BinaryImage *Img,
                                              va_t Addr);

/// The \p Count bytes at \p Addr in readable, non-executable image bytes as
/// imageStringComment reads a string, when they are UTF-8 text: a string the
/// program passes with its length, as Go passes its strings, has no
/// terminator and ends where its count says.  None when the bytes are not
/// all readable data or are not text.
std::optional<std::string> imageCountedStringComment(const BinaryImage *Img,
                                                     va_t Addr, uint64_t Count);

/// Preview a format embedded in PE code only at the matching external call
/// parameter. This does not classify the address as data or replace its value.
std::optional<std::string> codeFormatStringComment(const BinaryImage &Image,
                                                   va_t Addr,
                                                   llvm::StringRef Callee,
                                                   size_t Index);

/// Readable text in proven stack bytes, with its original observation address.
/// A comment only: the source retains every original load and store.
std::optional<std::string>
sourceFrameStringComment(const SourceFrameBytes &Value);

/// Display complete bounded conditional text and all required entry bytes;
/// never rewrite code or truncate it to the image-reference preview length.
void writeSourceImageStringComments(llvm::raw_ostream &OS,
                                    const SourceImageByteObservations &Values);

/// A string the image holds, as a C literal of exactly its bytes.
struct ImageCString {
  /// The element type: `char`, `char16_t` or `char32_t`, and its bytes.
  llvm::StringRef Element;
  unsigned UnitBytes = 1;
  /// `"..."`, `u"..."` or `U"..."`: the text where the UTF-8 source shows it,
  /// escapes for the bytes of another encoding and for controls.
  std::string Literal;
  /// Bytes the string occupies with its terminator.
  uint64_t Bytes = 0;
  /// The encoding and text when the literal escapes them (`GBK "你好"`, as
  /// imageStringComment reads them); empty when the literal shows the text.
  std::string Note;
};

/// The string that starts at \p Addr in readable, non-executable image bytes
/// as a C literal.  None when no string starts there, when a relocation
/// touches its bytes, or when its code units are not in the target's
/// (little-endian) byte order, which `u"..."` and `U"..."` hold.
std::optional<ImageCString>
imageCString(const BinaryImage *Img, va_t Addr,
             const RelocationProvenanceIndex *Relocations = nullptr);

/// Named class/struct returned by value.  MSVC x64 passes that object through
/// a hidden pointer in RCX.  Enums stay in RAX.  Forward-ref classes may
/// have Size 0.
inline bool isMsvcClassValueReturn(const TypeRef &Ty, Arch Architecture,
                                   BinaryFormat Format) {
  // A record the source says is C's (NdRecordPassing::ByValue) returns in
  // RAX when it fills one, two, four or eight bytes, as Win64 placement
  // reads it too; a class may not.
  return Architecture == Arch::X64 && Format == BinaryFormat::COFF && Ty &&
         Ty->Kind == NdTypeKind::Struct && !Ty->SourceName.empty() &&
         !Ty->IsEnum && Ty->Passing != NdRecordPassing::Complex &&
         !(Ty->Passing == NdRecordPassing::ByValue &&
           (Ty->Size == 1 || Ty->Size == 2 || Ty->Size == 4 || Ty->Size == 8));
}

/// A prototype may write `CStringT*` for a class it returns by value, and a
/// getter may really return `T*` in RAX: treat the pointer encoding as sret
/// only when a call site shows a hidden result pointer.  A PDB never encodes
/// a value return so.  CodeView gives such a function the class itself as
/// its return type, with the returns-UDT option, so a pointer to a record
/// whose layout came from a PDB is the pointer the function returns.
inline bool isMsvcPointerEncodedClassReturn(const TypeRef &Ty,
                                            Arch Architecture,
                                            BinaryFormat Format) {
  // A C declaration's pointer to a record is a pointer, in RAX, and so is a
  // PDB's.
  return Architecture == Arch::X64 && Format == BinaryFormat::COFF && Ty &&
         Ty->Kind == NdTypeKind::Ptr && Ty->Pointee &&
         Ty->Pointee->Kind == NdTypeKind::Struct &&
         !Ty->Pointee->SourceName.empty() && !Ty->Pointee->IsEnum &&
         Ty->Pointee->Passing != NdRecordPassing::ByValue &&
         Ty->Pointee->Passing != NdRecordPassing::Microsoft;
}

/// MSVC x64 returns a named C++ class/struct through a hidden pointer in RCX.
/// Enums stay in RAX.  A pointer-encoded prototype is included so
/// current-function prototypes still inject `result` for `CStringT*`
/// methods; externs must also see a real sret operand.
inline TypeRef msvcIndirectReturnRecordType(const TypeRef &Ty,
                                            Arch Architecture,
                                            BinaryFormat Format) {
  if (isMsvcClassValueReturn(Ty, Architecture, Format))
    return Ty;
  if (isMsvcPointerEncodedClassReturn(Ty, Architecture, Format))
    return Ty->Pointee;
  return nullptr;
}

inline const NdType *msvcIndirectReturnRecord(const TypeRef &Ty,
                                              Arch Architecture,
                                              BinaryFormat Format) {
  return msvcIndirectReturnRecordType(Ty, Architecture, Format).get();
}

inline bool isMsvcIndirectReturn(const TypeRef &Ty, Arch Architecture,
                                 BinaryFormat Format) {
  return msvcIndirectReturnRecord(Ty, Architecture, Format) != nullptr;
}

/// Place a declarator inside a C type, including nested function pointers.
/// An empty declarator produces the abstract type used by a cast.
/// SourceNames retains qualified/template names for checked type editors;
/// emitted C uses its identifier projection instead.
std::string declarationToC(const TypeRef &Ty, llvm::StringRef Declarator,
                           bool SourceNames = false);

std::string typeToCLLVM(llvm::Type *Ty);
/// Fixed, power-of-two integer vectors with native C lane widths.
bool isCIntegerVectorType(llvm::Type *Ty);
/// Native C integer, float, double, and bfloat vector storage types.
bool isCVectorType(llvm::Type *Ty);
std::string llvmStructName(llvm::StructType *ST);

std::string escapeCString(llvm::StringRef Str);

/// MSVC `<intrin.h>` GS/FS reads (`__readgsqword` / `__readfsdword`, …).
/// Implemented with the x86 C renderer.  \p SizeBytes is the access width.
/// Returns null when that width has no matching intrinsic.
const char *x86SegmentedReadIntrinsic(bool GS, unsigned SizeBytes);

/// The registers x64 Windows `int 2Dh` (the debug service) reads, in the
/// order the lifter passes them after the vector: the service code in RAX,
/// then RCX, RDX, R8 and R9.
llvm::ArrayRef<const char *> x86DebugServiceRegisters();

/// An x86 software interrupt as an MSVC `__asm` statement.  Inline asm cannot
/// take C expressions as operands, so each register input is first copied to a
/// block-scoped temporary.  \p Inputs pairs a register with the C text of its
/// value.  When \p ResultVar is not empty, \p ResultReg is moved into it
/// inside the same block.  A non-empty \p Instruction (e.g. `syscall`)
/// replaces the `int` instruction.
std::string renderX86InterruptAsm(
    unsigned Vector,
    llvm::ArrayRef<std::pair<const char *, std::string>> Inputs,
    llvm::StringRef ResultVar, llvm::StringRef ResultReg,
    llvm::StringRef Instruction = "");

/// Returns the platform-specific intrinsic headers for the given arch.
/// Dispatches to the per-arch lists implemented alongside the intrinsic
/// renderers (HighCIntrinsicRender{X86,ARM}.cpp).
llvm::SmallVector<const char *, 3> getArchIntrinsicHeaders(Arch TheArch);
llvm::SmallVector<const char *, 3> getX86IntrinsicHeaders();
llvm::SmallVector<const char *, 3> getARMIntrinsicHeaders();
/// Include a header with the target's feature guards and compiler spellings.
void emitTargetCHeader(llvm::raw_ostream &OS, Arch TheArch,
                       llvm::StringRef Header);

/// Whether those headers have a type \p Name, which a vector register holds.
/// A program's record of the name is another type: a unit spells it by its
/// tag, beside the header's typedef.
bool isIntrinsicVectorName(llvm::StringRef Name);

/// Emits \p Level levels of indentation (4 spaces each) to \p OS.
void emitCIndent(llvm::raw_ostream &OS, int Level);

/// Prefix every nonempty line of a multi-line snippet with \p Level indents.
/// A trailing newline does not emit an extra indented blank line.
void writeCIndentedSnippet(llvm::raw_ostream &OS, llvm::StringRef Text,
                           int Level);

} // namespace neverd

#endif // NEVERD_BACKEND_C_RENDER_CTYPEFORMAT_H

#ifndef NEVERD_LOADER_OBJC_OBJCFORMATTEDCALLS_H
#define NEVERD_LOADER_OBJC_OBJCFORMATTEDCALLS_H

#include "neverd/ir/SourceCallTypeHint.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

namespace neverd {
struct BinaryImage;

/// Promoted scalar arguments of a bounded declared format. NSString positional
/// slots must agree; predicate substitutions exclude quoted literals. Malformed
/// and unsupported forms fail instead of supplying partial argument lists.
std::optional<std::vector<TypeRef>>
objcFormatArgumentTypes(llvm::ArrayRef<uint16_t> Format,
                        SourceCallTypeHint::FormatSyntax Syntax =
                            SourceCallTypeHint::FormatSyntax::NSString);

/// Integer and pointer arguments of a narrow Windows CRT printf call.
/// Win64 keeps long at 32 bits. Floating arguments need both register
/// classes and are left to the ordinary variadic argument analysis.
std::optional<std::vector<TypeRef>>
win64PrintfArgumentTypes(const BinaryImage &Image, va_t FormatAddress);

/// Linux vsprintf also accepts L as a long-long integer qualifier.
/// Do not enable this extension for ordinary C or Objective-C formats.
std::optional<std::vector<TypeRef>>
linuxPrintfArgumentTypes(llvm::ArrayRef<uint16_t> Format);

/// Linux kernel variadics. A scanning conversion consumes a destination
/// pointer, not the promoted value used for printing the same letter.
std::optional<std::vector<TypeRef>>
linuxFormatArgumentTypes(llvm::ArrayRef<uint16_t> Format, unsigned WordBytes,
                         bool Scan);

/// Complete a declared message or C call using its format-language contract.
/// The caller supplies the independently validated fixed signature.
std::optional<SourceCallTypeHint>
bindObjCFormatArguments(const BinaryImage &Image, SourceCallTypeHint Call,
                        unsigned FormatParameter, va_t FormatAddress,
                        SourceCallTypeHint::FormatSyntax Syntax =
                            SourceCallTypeHint::FormatSyntax::NSString);

/// The promoted arguments the uniquely mapped immutable NUL-terminated C
/// printf format string at \p FormatAddress names, in order: nullopt where
/// its bytes are not such a string or the strict parser does not read it
/// whole (objcFormatArgumentTypes()).
std::optional<std::vector<TypeRef>>
cFormatArgumentTypes(const BinaryImage &Image, va_t FormatAddress);

/// Complete a declared C call using a uniquely mapped immutable NUL-terminated
/// printf format string and the caller-supplied fixed signature.
std::optional<SourceCallTypeHint> bindCFormatArguments(const BinaryImage &Image,
                                                       SourceCallTypeHint Call,
                                                       unsigned FormatParameter,
                                                       va_t FormatAddress);

/// Bind a dynamic message using an immutable format object and a declaration
/// agreed by the SDK and every matching runtime/protocol method.
std::optional<SourceCallTypeHint>
objcFormattedSourceCallHint(const BinaryImage &Image, llvm::StringRef Selector,
                            va_t FormatAddress);

/// Bind one control-flow join whose exact immutable format-object candidates
/// all require the same variadic ABI. A differing, duplicate, malformed, or
/// oversized candidate set is rejected rather than approximated.
std::optional<SourceCallTypeHint>
objcFormattedSourceCallHint(const BinaryImage &Image, llvm::StringRef Selector,
                            llvm::ArrayRef<va_t> FormatAddresses);

/// Bind a declared format message whose format object is dynamic but whose
/// actual argument list ends at the fixed prefix. No format contents are
/// inferred: the absence of a variadic tail is the complete ABI proof.
std::optional<SourceCallTypeHint>
objcDynamicFormatWithoutArgumentsSourceCallHint(const BinaryImage &Image,
                                                llvm::StringRef Selector);

/// Bind a declared format message whose dynamic format is followed only by
/// proven source pointers. This preserves their complete variadic carriers
/// without inferring what the runtime format text contains.
std::optional<SourceCallTypeHint>
objcDynamicFormatPointerArgumentsSourceCallHint(const BinaryImage &Image,
                                                llvm::StringRef Selector,
                                                unsigned PointerArguments);

/// Bind a nonempty tail of independently proven, already promoted 64-bit
/// integers. The caller must prove every value and the complete physical ABI.
std::optional<SourceCallTypeHint>
objcDynamicFormatInteger64ArgumentsSourceCallHint(
    const BinaryImage &Image, llvm::StringRef Selector,
    llvm::ArrayRef<TypeRef> IntegerArguments);
} // namespace neverd
#endif

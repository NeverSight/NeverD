//===- ItaniumEH.h - Itanium exception recovery driver --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Drives Itanium-model exception recovery for a loaded image: locates the
/// frame section, decodes its call frame information, resolves each frame's
/// personality and language-specific data area, and normalizes the result
/// into the image's \ref ExceptionInfo.
///
/// This runs after symbols, imports, and import veneers have been discovered,
/// because a personality routine is usually reached through a dynamically
/// bound slot whose file-image value names nothing.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_DWARF_ITANIUMEH_H
#define NEVERD_LOADER_DWARF_ITANIUMEH_H

#include "neverd/loader/BinaryImage.h"

#include <utility>
#include <vector>

namespace neverd::dwarf_eh {

/// Record the code extent of every frame in the call frame section, before
/// heuristic function discovery runs.  Each frame range becomes a known code
/// range, and an automatically named function whose only evidence is its
/// entry -- the `.eh_frame_hdr` search table holds nothing else -- takes its
/// frame's extent.  Discovery then guesses no function start inside a frame,
/// as it already does inside a PE `.pdata` range.  Language data is decoded
/// later, by parseItaniumExceptions.  A no-op for a relocatable object, whose
/// frames name their functions through relocations.
void recordFrameExtents(BinaryImage &Img);

/// The half-open address ranges of the unwinder's two tables, `.eh_frame_hdr`
/// and `.eh_frame`, where nothing but the program header of an ELF image tells
/// them from the code they are loaded with: the file has no section headers,
/// and its linker gave them no segment of their own.  No function begins in
/// one.
std::vector<std::pair<va_t, va_t>> frameTablesAmongCode(const BinaryImage &Img);

/// Decode `.eh_frame` / `__eh_frame` and every LSDA it names into
/// `Img.ExceptionMetadata`.  A no-op for an image without a frame section.
///
/// Existing records are preserved: a MinGW PE legitimately carries both a
/// `.pdata` directory and Itanium tables, and each describes a different part
/// of the same image.
void parseItaniumExceptions(BinaryImage &Img);

/// Bind each frame GCC's hot/cold partitioning split from its function
/// (`foo.cold`, entered by a jump with the function's frame) to the one
/// function whose direct branches enter it with the frame its rules
/// describe: the parent owns its code, as an x64 chained unwind record's
/// primary does, and its start begins no function.  Frames with landing pads
/// of their own stay functions.  Called by parseItaniumExceptions.
void bindColdFragments(BinaryImage &Img);

/// Re-decode one function's LSDA after its personality has changed.
///
/// \p Function is a staging copy whose personality already carries the new
/// classification.  The replacement is accepted only when the original FDE
/// and LSDA provenance are present and the new decode is complete; otherwise
/// the function is left untouched and false is returned.
bool refreshItaniumLanguageData(const BinaryImage &Img,
                                ExceptionFunction &Function);

} // namespace neverd::dwarf_eh

#endif // NEVERD_LOADER_DWARF_ITANIUMEH_H

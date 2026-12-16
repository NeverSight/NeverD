//===- ARMModes.h - ARM and Thumb modes as an agent reads them --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What an agent is told about the instruction modes of a 32-bit ARM image.
///
/// An image that does not record whether a function is ARM or Thumb code is
/// not decoded there.  The person who loaded it may assert the mode of a
/// function, and the engine then decodes as told.  An agent reads which
/// modes are asserted, since they are that person's word and not the
/// image's, and where a mode is missing it reads who can supply it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_BINARY_ARMMODES_H
#define NEVERD_TOOLS_COMMON_BINARY_ARMMODES_H

#include "common/transport/Json.h"

#include <functional>

namespace neverd::binary_tools::arm_modes {
using transport::Json;

/// The code of a failure for want of an instruction mode.
inline constexpr char UnknownModeCode[] = "instruction_mode_unknown";

/// The function modes the load choice of the metadata payload \p Metadata
/// asserts, as {"0xADDRESS": "arm" | "thumb"}; null where it asserts none.
Json asserted(const Json &Metadata);

/// Rewords the error of the failed worker response \p Response where the
/// engine could not tell ARM from Thumb.  The engine words the remedy for
/// its command line, which an agent does not have.  A failure to decode at
/// an address is the engine's for every architecture with instruction
/// modes, so \p ARMImage is asked whether the image is 32-bit ARM first.
void rewordUnknownMode(Json &Response, const std::function<bool()> &ARMImage);

} // namespace neverd::binary_tools::arm_modes

#endif // NEVERD_TOOLS_COMMON_BINARY_ARMMODES_H
